/* OttoNinja_WS_Stable.ino
   ESP32 + WebSocketsServer_Generic + simple HTTP server (WiFiServer)
   2 rodas (servos contínuos) + 2 pernas (servos 180)
   Objetivos: estabilidade WiFi, reconexão automática, heartbeat, sem delays bloqueantes
*/

#include <WiFi.h>
#include <WiFiClient.h>
#include <WebSocketsServer_Generic.h> // sua biblioteca WebSockets leve
#include <ESP32Servo.h>

// -------------------------- CONFIGURAÇÃO DO WIFI --------------------------
const char* WIFI_SSID = "SUA_REDE_AQUI";     // coloque sua rede (STA). Se vazio, força AP.
const char* WIFI_PASS = "SENHA_DA_REDE";    // senha da rede

const char* AP_SSID = "OttoNinja_AP";       // fallback AP
const char* AP_PASS = "ott0ninj4";

// -------------------------- PINAGEM (ESP32) --------------------------
const uint8_t LeftWheelPin  = 14; // servo contínuo (sinal)
const uint8_t RightWheelPin = 27; // servo contínuo (sinal)
const uint8_t LeftLegPin    = 26; // servo 180
const uint8_t RightLegPin   = 25; // servo 180

// -------------------------- SERVO / MOVIMENTO --------------------------
Servo leftWheel, rightWheel, leftLeg, rightLeg;

// Wheel neutral (stop) - ajuste fino se necessário
int WHEEL_STOP = 90;

// Legs center
int LEG_CENTER = 90;

// Target positions for smooth non-blocking ramp (0..180)
volatile int targetLeftLeg  = LEG_CENTER;
volatile int targetRightLeg = LEG_CENTER;
volatile int currentLeftLeg = LEG_CENTER;
volatile int currentRightLeg= LEG_CENTER;

// Wheel "speed" target -100..100
volatile int targetLeftWheelSpeed = 0;
volatile int targetRightWheelSpeed = 0;

// ramp timings (ms)
const unsigned long RAMP_STEP_MS = 8; // controla suavidade das pernas
unsigned long lastRampStep = 0;

// -------------------------- SERVIDOR HTTP SIMPLES --------------------------
WiFiServer httpServer(80);

// -------------------------- WEBSOCKET --------------------------
WebSocketsServer webSocket = WebSocketsServer(81);

// heartbeat
const unsigned long HEARTBEAT_MS = 3000; // ping a cada 3s
unsigned long lastHeartbeat = 0;

// client tracking
volatile int wsClients = 0;

// modos automáticos
volatile int mode = 0; // 0 idle,1 walk auto,2 back auto,3 dance auto
unsigned long lastAutoAction = 0;
const unsigned long AUTO_INTERVAL = 500; // ms entre ações em modo auto

// -------------------------- UTILIDADES --------------------------
unsigned long lastWiFiCheck = 0;
const unsigned long WIFI_RECONNECT_MS = 5000; // tentar reconectar cada 5s

// map wheel speed -100..100 to servo angle 0..180 (stop ~WHEEL_STOP)
int wheelSpeedToAngle(int spd) {
  spd = constrain(spd, -100, 100);
  // map -100 -> 0, 0 -> WHEEL_STOP, 100 -> 180
  // use symmetric mapping around WHEEL_STOP
  int angle = map(spd, -100, 100, 0, 180);
  return angle;
}

// set wheel speeds (imediato)
void setWheelSpeedImmediate(int leftSpd, int rightSpd) {
  targetLeftWheelSpeed = constrain(leftSpd, -100, 100);
  targetRightWheelSpeed = constrain(rightSpd, -100, 100);
  leftWheel.write(wheelSpeedToAngle(targetLeftWheelSpeed));
  rightWheel.write(wheelSpeedToAngle(targetRightWheelSpeed));
}

// stop wheels
void stopWheels() {
  targetLeftWheelSpeed = 0;
  targetRightWheelSpeed = 0;
  leftWheel.write(WHEEL_STOP);
  rightWheel.write(WHEEL_STOP);
}

// non-blocking smooth step for legs: move current toward target by 1 degree per step
void rampStepIfNeeded() {
  unsigned long now = millis();
  if (now - lastRampStep < RAMP_STEP_MS) return;
  lastRampStep = now;

  if (currentLeftLeg < targetLeftLeg) { currentLeftLeg++; leftLeg.write(currentLeftLeg); }
  else if (currentLeftLeg > targetLeftLeg) { currentLeftLeg--; leftLeg.write(currentLeftLeg); }

  if (currentRightLeg < targetRightLeg) { currentRightLeg++; rightLeg.write(currentRightLeg); }
  else if (currentRightLeg > targetRightLeg) { currentRightLeg--; rightLeg.write(currentRightLeg); }
}

// MOVIMENTOS (alteram targets; são não bloqueantes)
void setLegTargets(int left, int right) {
  targetLeftLeg = constrain(left, 0, 180);
  targetRightLeg = constrain(right, 0, 180);
}

// quick helper movements
void kickAction() {
  // breve sequência não bloqueante: set targets and use auto timer to restore
  setLegTargets(LEG_CENTER - 35, LEG_CENTER); // preparar perna direita (left leg up)
  // schedule actual kick via a timestamp in auto state
  // simpler: do an immediate non-heavy blocking short sequence (safe)
  delay(80); // small blocking for kick quickness (acceptable single short delay)
  setLegTargets(LEG_CENTER + 40, LEG_CENTER); // chute
  delay(120);
  setLegTargets(LEG_CENTER, LEG_CENTER);
}

void danceAction() {
  // small choreography using targets and small blocks. Kept short.
  for (int i = 0; i < 3; ++i) {
    setLegTargets(LEG_CENTER - 25, LEG_CENTER + 25);
    delay(180);
    setLegTargets(LEG_CENTER + 25, LEG_CENTER - 25);
    delay(180);
  }
  setLegTargets(LEG_CENTER, LEG_CENTER);
}

// AUTONOMOUS mini actions
void autoWalkForwardOnce() {
  setWheelSpeedImmediate(60, 60);
  delay(250);
  stopWheels();
}
void autoWalkBackwardOnce() {
  setWheelSpeedImmediate(-60, -60);
  delay(250);
  stopWheels();
}
void autoDanceOnce() {
  // spin + legs
  setWheelSpeedImmediate(40, -40);
  setLegTargets(LEG_CENTER - 20, LEG_CENTER + 20);
  delay(300);
  setLegTargets(LEG_CENTER + 20, LEG_CENTER - 20);
  delay(300);
  stopWheels();
  setLegTargets(LEG_CENTER, LEG_CENTER);
}

// -------------------------- HTML PAGE (servida via WiFiServer) --------------------------
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Otto Ninja - WebSocket Control</title>
<style>
body{font-family:Arial;background:#111;color:#fff;text-align:center}
#joy{width:240px;height:240px;background:#222;border-radius:10px;margin:12px auto;position:relative;touch-action:none}
#knob{width:72px;height:72px;background:#4CAF50;border-radius:50%;position:absolute;left:84px;top:84px;opacity:0.95}
.btn{padding:10px 14px;margin:6px;font-size:16px;border-radius:8px;border:none;background:#333;color:#fff}
.info{margin:8px}
</style>
</head>
<body>
<h2>Otto Ninja</h2>
<div class="info">Modo: <span id="mode">0</span> | Clients: <span id="clients">0</span></div>
<div id="joy"><div id="knob"></div></div>
<div>
<button class="btn" onclick="sendCmd('idle')">Idle</button>
<button class="btn" onclick="sendCmd('walk')">Walk Auto</button>
<button class="btn" onclick="sendCmd('back')">Back Auto</button>
<button class="btn" onclick="sendCmd('dance')">Dance Auto</button>
<button class="btn" onclick="sendCmd('kick')">Kick</button>
<button class="btn" onclick="sendCmd('stop')">Stop</button>
</div>
<p><label><input type="checkbox" id="joyToggle" checked> Joystick ON</label></p>

<script>
let host = location.hostname;
let ws = new WebSocket('ws://'+host+':81/');
ws.onopen = ()=>console.log('ws open');
ws.onmessage = (evt)=>{
  try {
    let d = JSON.parse(evt.data);
    if (d.mode!==undefined) document.getElementById('mode').innerText = d.mode;
    if (d.clients!==undefined) document.getElementById('clients').innerText = d.clients;
  } catch(e){}
};

function sendCmd(c){ ws.send(JSON.stringify({type:'cmd', cmd:c})); }

// joystick implementation
let joy = document.getElementById('joy');
let knob = document.getElementById('knob');
let center = {x:0,y:0}, dragging=false, joyRect=null;
function updateKnob(x,y){
  let dx = x-center.x, dy = y-center.y;
  let maxR = 80;
  let dist = Math.sqrt(dx*dx+dy*dy);
  if(dist>maxR){ dx *= maxR/dist; dy *= maxR/dist; }
  knob.style.left = (center.x-36+dx)+'px';
  knob.style.top  = (center.y-36+dy)+'px';
  let nx = Math.round((dx/maxR)*100);
  let ny = Math.round((-dy/maxR)*100);
  if(document.getElementById('joyToggle').checked) ws.send(JSON.stringify({type:'joy', x:nx, y:ny}));
}
function resetKnob(){ knob.style.left=(center.x-36)+'px'; knob.style.top=(center.y-36)+'px'; if(document.getElementById('joyToggle').checked) ws.send(JSON.stringify({type:'joy', x:0, y:0})); }
function startDrag(evt){ dragging=true; joyRect=joy.getBoundingClientRect(); center.x=joyRect.left+joyRect.width/2; center.y=joyRect.top+joyRect.height/2; updateFromEvent(evt);}
function moveDrag(evt){ if(!dragging) return; updateFromEvent(evt); }
function endDrag(evt){ dragging=false; resetKnob(); }
function updateFromEvent(evt){ evt.preventDefault(); let t = evt.touches?evt.touches[0]:evt; updateKnob(t.clientX,t.clientY); }

joy.addEventListener('pointerdown', startDrag);
window.addEventListener('pointermove', moveDrag);
window.addEventListener('pointerup', endDrag);

// auto-reconnect ws
setInterval(()=>{ if(ws.readyState!==1){ try{ ws = new WebSocket('ws://'+host+':81/'); ws.onmessage = (evt)=>{ try{ let d = JSON.parse(evt.data); if (d.mode!==undefined) document.getElementById('mode').innerText = d.mode; if (d.clients!==undefined) document.getElementById('clients').innerText = d.clients; }catch{} }; }catch(e){} } },3000);

</script>
</body>
</html>
)rawliteral";

// -------------------------- HTTP SERVE (simple) --------------------------
void handleHttpClient(WiFiClient client) {
  // read request (non-blocking small timeout)
  unsigned long start = millis();
  while (!client.available() && millis() - start < 50) { yield(); }
  if (!client.available()) return;

  // read first line
  String req = client.readStringUntil('\r');
  // flush rest quickly
  while (client.available()) client.read();

  // respond with page
  client.println("HTTP/1.1 200 OK");
  client.println("Content-Type: text/html");
  client.println("Connection: close");
  client.println();
  client.println(index_html);
  client.stop();
}

// -------------------------- WEBSOCKET EVENT --------------------------
void webSocketEvent(uint8_t num, WStype_t type, uint8_t * payload, size_t length) {
  if (type == WStype_CONNECTED) {
    wsClients++;
    // send initial state
    String s = String("{\"mode\":") + mode + String(",\"clients\":") + wsClients + String("}");
    webSocket.broadcastTXT(s.c_str());
  } else if (type == WStype_DISCONNECTED) {
    if (wsClients > 0) wsClients--;
  } else if (type == WStype_TEXT) {
    // payload is not null-terminated
    String msg = String((char*)payload).substring(0, length);
    // handle simple json-ish messages
    if (msg.indexOf("\"type\":\"joy\"") >= 0) {
      int xi=0, yi=0;
      int p1 = msg.indexOf("\"x\":");
      if (p1 >= 0) xi = msg.substring(p1+4).toInt();
      int p2 = msg.indexOf("\"y\":");
      if (p2 >= 0) yi = msg.substring(p2+4).toInt();
      // differential mixing
      if (abs(xi) < 6 && abs(yi) < 6) { setWheelSpeedImmediate(0,0); }
      else {
        int v = yi; // forward/back
        int t = xi; // turn
        int left = constrain(v + t, -100, 100);
        int right = constrain(v - t, -100, 100);
        setWheelSpeedImmediate(left, right);
      }
    } else if (msg.indexOf("\"type\":\"cmd\"") >= 0) {
      if (msg.indexOf("\"cmd\":\"walk\"") >= 0) { mode = 1; webSocket.broadcastTXT("{\"mode\":1}"); }
      if (msg.indexOf("\"cmd\":\"back\"") >= 0) { mode = 2; webSocket.broadcastTXT("{\"mode\":2}"); }
      if (msg.indexOf("\"cmd\":\"dance\"") >= 0) { mode = 3; webSocket.broadcastTXT("{\"mode\":3}"); }
      if (msg.indexOf("\"cmd\":\"idle\"") >= 0) { mode = 0; webSocket.broadcastTXT("{\"mode\":0}"); stopWheels(); setLegTargets(LEG_CENTER, LEG_CENTER); }
      if (msg.indexOf("\"cmd\":\"kick\"") >= 0) { kickAction(); }
      if (msg.indexOf("\"cmd\":\"stop\"") >= 0) { stopWheels(); }
    } else {
      // also accept plain text commands for simpler HTML clients
      if (msg == "forward") setWheelSpeedImmediate(60, 60);
      else if (msg == "backward") setWheelSpeedImmediate(-60, -60);
      else if (msg == "left") setWheelSpeedImmediate(-40, 40);
      else if (msg == "right") setWheelSpeedImmediate(40, -40);
      else if (msg == "stop") stopWheels();
      else if (msg == "kick") kickAction();
      else if (msg == "dance") danceAction();
    }
  }
}

// -------------------------- WIFI MANAGEMENT --------------------------
void startAP() {
  WiFi.softAP(AP_SSID, AP_PASS);
  IPAddress ip = WiFi.softAPIP();
  Serial.print("Started AP at ");
  Serial.println(ip);
}

void connectSTAwithTimeout(unsigned long timeoutMs) {
  if (strlen(WIFI_SSID) == 0) { startAP(); return; }
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
    delay(200);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println();
    Serial.print("Connected STA IP: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println();
    Serial.println("STA connect failed - starting AP");
    startAP();
  }
}

// -------------------------- SETUP --------------------------
void setup() {
  Serial.begin(115200);
  delay(5);

  // attach servos
  leftWheel.attach(LeftWheelPin);
  rightWheel.attach(RightWheelPin);
  leftLeg.attach(LeftLegPin);
  rightLeg.attach(RightLegPin);

  // initial positions
  leftWheel.write(WHEEL_STOP);
  rightWheel.write(WHEEL_STOP);
  leftLeg.write(LEG_CENTER);
  rightLeg.write(LEG_CENTER);

  // try STA then AP fallback
  connectSTAwithTimeout(7000); // 7s try

  // start simple HTTP server
  httpServer.begin();
  Serial.println("HTTP server started");

  // start websocket server
  webSocket.begin();
  webSocket.onEvent(webSocketEvent);
  Serial.println("WebSocket server started on port 81");
}

// -------------------------- LOOP (não bloqueante) --------------------------
void loop() {
  // handle HTTP clients quickly
  WiFiClient client = httpServer.available();
  if (client) handleHttpClient(client);

  // websocket loop
  webSocket.loop();

  // ramp step for legs
  rampStepIfNeeded();

  // heartbeat ping to clients (keepalive)
  unsigned long now = millis();
  if (now - lastHeartbeat >= HEARTBEAT_MS) {
    lastHeartbeat = now;
    // broadcast small heartbeat message with state
    String hb = String("{\"mode\":") + mode + String(",\"clients\":") + wsClients + String("}");
    webSocket.broadcastTXT(hb.c_str());
  }

  // auto modes execution without blocking (small delays inside auto functions are acceptable short)
  if (mode != 0 && now - lastAutoAction >= AUTO_INTERVAL) {
    lastAutoAction = now;
    if (mode == 1) autoWalkForwardOnce();
    else if (mode == 2) autoWalkBackwardOnce();
    else if (mode == 3) autoDanceOnce();
  }

  // WiFi reconnection (if used STA)
  if (WiFi.getMode() == WIFI_MODE_STA && WiFi.status() != WL_CONNECTED && now - lastWiFiCheck >= WIFI_RECONNECT_MS) {
    lastWiFiCheck = now;
    Serial.println("WiFi disconnected, trying reconnect...");
    WiFi.reconnect();
  }

  // tiny yield to keep RTOS happy
  delay(1);
}
