#include <ESP8266WiFi.h>
#include <ESPAsyncTCP.h>
#include <ESPAsyncWebServer.h>

// --- Wi-Fi Hotspot ---
const char* ssid = "Car_Control";
const char* password = "12345678";

// --- Motor pins ---
const int IN1 = D1;
const int IN2 = D2;
const int IN3 = D3;
const int IN4 = D4;

// --- Sensor pin ---
const int VOLTAGE_PIN = A0;   // Connect "S" pin of sensor here

// --- Global Variables ---
float entryBattery = 0;
bool firstRead = true;
float latestCost = 0.0;       // Charging cost from ESP32

// --- Server & WebSocket ---
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

// ---------------------------------------
// MOTOR CONTROL FUNCTIONS
// ---------------------------------------
void stopMotors() {
  digitalWrite(IN1, LOW); digitalWrite(IN2, LOW);
  digitalWrite(IN3, LOW); digitalWrite(IN4, LOW);
}
void moveForward() { digitalWrite(IN1,HIGH); digitalWrite(IN2,LOW); digitalWrite(IN3,HIGH); digitalWrite(IN4,LOW); }
void moveBackward() { digitalWrite(IN1,LOW); digitalWrite(IN2,HIGH); digitalWrite(IN3,LOW); digitalWrite(IN4,HIGH); }
void turnLeft() { digitalWrite(IN1,LOW); digitalWrite(IN2,HIGH); digitalWrite(IN3,HIGH); digitalWrite(IN4,LOW); }
void turnRight() { digitalWrite(IN1,HIGH); digitalWrite(IN2,LOW); digitalWrite(IN3,LOW); digitalWrite(IN4,HIGH); }

// ---------------------------------------
// BATTERY MONITORING (FINAL FIXED VERSION)
// ---------------------------------------
float readVoltage() {
  int adc = analogRead(VOLTAGE_PIN);

  // NodeMCU analog range: 0–1023 → 0–3.3V
  float voltageAtADC = adc * (3.3 / 1023.0);

  // External voltage sensor: divides by 5
  float batteryVoltage = voltageAtADC * 5.0;

  return batteryVoltage;
}

// --- Battery Percentage for 3.7V Li-ion ---
float readBatteryPercent() {
  float v = readVoltage();

  // Li-ion voltage range (safe usable range)
  float minV = 3.30;   // 0%
  float maxV = 4.20;   // 100%

  // Prevent invalid division
  if (v < minV) return 0;
  if (v > maxV) return 100;

  float pct = (v - minV) * 100.0 / (maxV - minV);

  // Safety clamp
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;

  return pct;
}

// ---------------------------------------
// WEBSOCKET MESSAGE HANDLER
// ---------------------------------------
String lastCommand = "stop";

void handleWebSocketMessage(void *arg, uint8_t *data, size_t len) {
  AwsFrameInfo info = (AwsFrameInfo)arg;
   
  if(info->final && info->opcode == WS_TEXT) {
    data[len] = 0;
    String msg = (char*)data;

    // -----------------------------
    // COST UPDATE FROM ESP32
    // -----------------------------
    if (msg.startsWith("cost:")) {
      String costStr = msg.substring(5);
      latestCost = costStr.toFloat();

      // Broadcast cost to all connected browsers
      String jsonCost = "{\"cost\":" + String(latestCost, 2) + "}";
      ws.textAll(jsonCost);

      Serial.println("Received Cost from ESP32: " + String(latestCost));
      return;
    }

    // -----------------------------
    // MOTOR COMMANDS
    // -----------------------------
    if(msg != lastCommand) { 
      lastCommand = msg;
      if(msg == "forward") moveForward();
      else if(msg == "backward") moveBackward();
      else if(msg == "left") turnLeft();
      else if(msg == "right") turnRight();
      else stopMotors();
    }
  }
}

void onWsEvent(AsyncWebSocket *server, AsyncWebSocketClient *client,
               AwsEventType type, void *arg, uint8_t *data, size_t len) {
  if(type == WS_EVT_DATA){
    handleWebSocketMessage(arg,data,len);
  }
}

// ---------------------------------------
// WEBPAGE HTML (Updated to show COST)
// ---------------------------------------
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Car Control Dashboard</title>

<style>
body {
  font-family: 'Segoe UI', sans-serif;
  margin:0; padding:0;
  background: #0d0d0d;
  color: #fff;
  text-align:center;
}

/* === Page Layout: 2 Columns === */
.container {
  display: flex;
  flex-direction: row;
  justify-content: space-around;
  align-items: flex-start;
  padding: 10px;
  gap: 10px;
}

@media (max-width: 680px) {
  .container {
    flex-direction: column;
    align-items: center;
  }
}

h1 {
  margin: 15px 0;
  color: #00fff6;
  text-shadow: 0 0 15px #00fff6;
}

/* === Status Card (Left Column) === */
.status-card {
  width: 45%;
  max-width: 320px;
  background: rgba(255,255,255,0.05);
  padding: 15px 10px;
  border-radius: 15px;
  box-shadow:0 0 25px rgba(0,255,255,0.3);
}

.status-card span {
  font-weight:bold;
  color:#00fff6;
  display: inline-block;
}

/* Circular Battery */
.battery-circle {
  width: 110px;
  height: 110px;
  margin: 10px auto;
  border-radius: 50%;
  background: rgba(255,255,255,0.05);
  display: flex;
  align-items:center;
  justify-content:center;
}
.battery-level-circle {
  width: 90px;
  height: 90px;
  border-radius: 50%;
  background: conic-gradient(#4caf50 0% 0%, rgba(255,255,255,0.1) 0% 100%);
  display: flex;
  align-items:center;
  justify-content:center;
  color: #fff;
  font-weight: bold;
  font-size: 1.1em;
}

/* === Joystick (Right Column) === */
.joystick-container {
  width:250px;
  height:250px;
  background: radial-gradient(circle at center, #222244, #111122);
  border-radius:50%;
  box-shadow: 0 0 25px #00fff6;
  position: relative;
  touch-action:none;
}

.joystick {
  position:absolute;
  left:50%;
  top:50%;
  width:80px;
  height:80px;
  margin-left:-40px;
  margin-top:-40px;
  background: #00fff6;
  border-radius:50%;
  box-shadow:0 0 20px #00fff6, 0 0 40px #00fff6;
}
</style>
</head>

<body>

<h1>🚗 Car Control</h1>

<div class="container">

  <div class="status-card">
      Battery: <span id="battery">0</span>%<br>
      Voltage: <span id="voltage">0.00</span> V<br>
      Charged: <span id="charged">0</span>%<br>
      Cost: <span id="cost">0.00</span> ₹<br>

      <div class="battery-circle">
        <div class="battery-level-circle" id="batteryCircle">0%</div>
      </div>
  </div>

  <div class="joystick-container" id="joyContainer">
      <div class="joystick" id="joystick"></div>
  </div>

</div>

<script>
let ws = new WebSocket('ws://' + location.hostname + '/ws');
ws.onopen = ()=>console.log("WS connected");
ws.onmessage = (event)=>{
  try {
    const data = JSON.parse(event.data);
    if (data.cost !== undefined) {
      document.getElementById('cost').textContent = data.cost.toFixed(2);
    }
  } catch(e){}
};

ws.onclose = ()=>{
  console.log("WS closed, reconnecting...");
  setTimeout(()=>{ ws = new WebSocket('ws://' + location.hostname + '/ws'); },1000);
};

let lastDir = "stop";
function sendCommand(cmd){
  if(cmd !== lastDir && ws.readyState===WebSocket.OPEN){
    lastDir = cmd;
    ws.send(cmd);
  }
}

/* === Joystick Script === */
let joystick = document.getElementById('joystick');
let container = document.getElementById('joyContainer');

function handleMove(e){
  e.preventDefault();
  let rect = container.getBoundingClientRect();
  let x = (e.touches?e.touches[0].clientX:e.clientX) - rect.left - rect.width/2;
  let y = (e.touches?e.touches[0].clientY:e.clientY) - rect.top - rect.height/2;

  let maxDist = rect.width/2 - 50;
  let dist = Math.min(Math.hypot(x,y), maxDist);
  let angle = Math.atan2(y,x);

  joystick.style.transform = translate(${dist*Math.cos(angle)}px,${dist*Math.sin(angle)}px);

  let cmd = "stop";
  if(Math.abs(x) > Math.abs(y)) cmd = x>0 ? "right" : "left";
  else cmd = y>0 ? "backward" : "forward";

  sendCommand(cmd);
}

function handleEnd(){
  joystick.style.transform='translate(0,0)';
  sendCommand('stop');
}

container.addEventListener('mousedown', handleMove);
container.addEventListener('mousemove', (e)=>{ if(e.buttons) handleMove(e); });
container.addEventListener('mouseup', handleEnd);
container.addEventListener('mouseleave', handleEnd);
container.addEventListener('touchstart', handleMove);
container.addEventListener('touchmove', handleMove);
container.addEventListener('touchend', handleEnd);

/* === Battery Updater === */
function updateStatus(){
  fetch('/status')
  .then(r=>r.json())
  .then(data=>{
    document.getElementById('battery').textContent = data.battery.toFixed(1);
    document.getElementById('voltage').textContent = data.voltage.toFixed(2);
    document.getElementById('charged').textContent = data.charged.toFixed(1);
    document.getElementById('cost').textContent = data.cost.toFixed(2);

    let circle = document.getElementById('batteryCircle');
    circle.textContent = data.battery.toFixed(1) + "%";

    let color = "#4caf50";
    if(data.battery<=20) color="#f44336";
    else if(data.battery<=50) color="#ff9800";

    circle.style.background = 
      conic-gradient(${color} 0% ${data.battery}%, rgba(255,255,255,0.1) ${data.battery}% 100%);
  });
}
setInterval(updateStatus,1000);
window.onload = updateStatus;
</script>

</body>
</html>
)rawliteral";

// ---------------------------------------
// SERVER SETUP
// ---------------------------------------
void setup() {
  Serial.begin(115200);

  pinMode(IN1, OUTPUT); pinMode(IN2, OUTPUT);
  pinMode(IN3, OUTPUT); pinMode(IN4, OUTPUT);
  stopMotors();

  WiFi.softAP(ssid,password);
  Serial.println("Hotspot started: " + String(ssid));

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){
    request->send_P(200,"text/html",index_html);
  });

  server.on("/status", HTTP_GET, [](AsyncWebServerRequest *request){
    float v = readVoltage();
    float battery = readBatteryPercent();

    if(firstRead){ entryBattery=battery; firstRead=false; }

    float charged = battery - entryBattery;
    if(charged<0) charged=0;

    String json = "{\"battery\":"+String(battery,1)+
                  ",\"voltage\":"+String(v,2)+
                  ",\"charged\":"+String(charged,1)+
                  ",\"cost\":"+String(latestCost,2)+"}";

    request->send(200,"application/json",json);
  });

  server.begin();
  Serial.println("Web server & WebSocket started");
}

void loop() {
  ws.cleanupClients();
}
