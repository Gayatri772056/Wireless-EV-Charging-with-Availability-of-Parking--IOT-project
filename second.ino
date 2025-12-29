/*
  ESP32 - Smart Parking System (Final Fixed)
  - Relay: Active LOW (LOW=ON), Initialized HIGH
  - Ultrasonic: Added 30ms delays between sensors to fix detection errors
  - Display: "Smart Parking" / "1:F 2:F 3:F"
  - Pins: Entry=27, Exit=26
*/

#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <WebSocketsClient.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>

/* ===== USER CONFIG ===== */
const char* carAP_SSID = "Car_Control";    
const char* carAP_PASS = "12345678";
const char* carAP_IP   = "192.168.4.1";    

float rate_per_percent = 10.0; // ₹ per 1% charged

/* ===== HARDWARE PINS ===== */
#define LCD_ADDR 0x27
LiquidCrystal_I2C lcd(LCD_ADDR, 16, 2);

Servo gateServo;
#define SERVO_PIN 18
const int ANGLE_OPEN  = 90;
const int ANGLE_CLOSE = 0;

// RELAY: Active LOW (LOW = ON)
const int RELAY_PIN     = 23; 
// IR SENSORS: Swapped per your latest code (Entry 27, Exit 26)
const int IR_ENTRY_PIN = 27; // INPUT_PULLUP, LOW = object detected
const int IR_EXIT_PIN  = 26; // INPUT_PULLUP, LOW = object detected
const int METAL_PIN    = 34; // PC817 output: LOW = metal detected
const int SAFETY_PIN   = 32; // INPUT_PULLUP, LOW = safety pressed

// Ultrasonic HC-SR04
const int TRIG1 = 13; const int ECHO1 = 12;
const int TRIG2 = 14; const int ECHO2 = 15;
const int TRIG3 = 25; const int ECHO3 = 33;
const float OCC_THRESH_CM = 10.0;

/* ===== NETWORK & UI ===== */
AsyncWebServer server(80);
WebSocketsClient wsClient;
bool wsConnected = false;

/* ===== STATE ===== */
enum SystemState {
  IDLE,
  VERIFYING_METAL,
  ACCESS_DENIED,
  ALLOCATE_SLOT,
  GATE_OPEN_ENTRY,
  GATE_OPEN_EXIT,
  SHOW_BILL
};
SystemState currentState = IDLE;

struct Slot { bool occupied; float dist; };
Slot slots[3];

bool slot1Prev = false;
bool coilOn = false;
float batPercent = 0.0;
float batCharged = 0.0;
float chargeStartCharged = 0.0;
float currentCost = 0.0;
float finalBill = 0.0;

unsigned long lastPollMillis = 0;
const unsigned long POLL_INTERVAL = 1200;

unsigned long stateTimestamp = 0;
unsigned long entryLowStart = 0;

/* ===== UTILITIES ===== */
void lcdLine(int row, const String &s) {
  String out = s;
  if (out.length() > 16) out = out.substring(0,16);
  while (out.length() < 16) out += ' ';
  lcd.setCursor(0, row);
  lcd.print(out);
}

void relaySet(bool on) {
  // ACTIVE-LOW relay: LOW -> ON, HIGH -> OFF
  digitalWrite(RELAY_PIN, on ? LOW : HIGH);
  coilOn = on;
}

/* Read median of 3 readings from HC-SR04 */
float readUltrasonicMedian(int trigPin, int echoPin) {
  float r[3];
  for (int i=0; i<3; ++i) {
    digitalWrite(trigPin, LOW);
    delayMicroseconds(2);
    digitalWrite(trigPin, HIGH);
    delayMicroseconds(10);
    digitalWrite(trigPin, LOW);
    unsigned long duration = pulseIn(echoPin, HIGH, 25000); // 25ms timeout
    if (duration == 0) r[i] = 999.0f;
    else r[i] = (duration / 2.0f) * 0.0343f;
    delay(5); // Small delay between pings in the median burst
  }
  // Sort
  if (r[0] > r[1]) { float t=r[0]; r[0]=r[1]; r[1]=t; }
  if (r[1] > r[2]) { float t=r[1]; r[1]=r[2]; r[2]=t; }
  if (r[0] > r[1]) { float t=r[0]; r[0]=r[1]; r[1]=t; }
  return r[1];
}

bool metalDetected() {
  int lowCount = 0;
  const int SAMPLES = 10;
  for (int i=0; i<SAMPLES; ++i) {
    if (digitalRead(METAL_PIN) == LOW) lowCount++;
    delay(4);
  }
  return (lowCount >= (SAMPLES * 0.75)); 
}

int suggestSlot() {
  if (!slots[0].occupied) return 1;
  if (!slots[1].occupied) return 2;
  if (!slots[2].occupied) return 3;
  return -1;
}

/* ===== CAR POLLING & WS ===== */
void connectToCarAP() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(carAP_SSID, carAP_PASS);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) {
    delay(200);
    Serial.print(".");
  }
}

bool pollCarStatus() {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  String url = String("http://") + carAP_IP + "/status";
  http.begin(url);
  http.setTimeout(800);
  int code = http.GET();
  if (code == HTTP_CODE_OK) {
    String payload = http.getString();
    DynamicJsonDocument doc(512);
    auto err = deserializeJson(doc, payload);
    if (!err) {
      batPercent = doc["battery"] | batPercent;
      batCharged = doc["charged"] | batCharged;
      http.end();
      return true;
    }
  }
  http.end();
  return false;
}

void pushCostToCar(float c) {
  if (!wsConnected) return;
  char buf[32];
  snprintf(buf, sizeof(buf), "cost:%.2f", c);
  wsClient.sendTXT(buf);
}

/* ===== DASHBOARD HTML ===== */
const char dashboard_html[] PROGMEM = R"rawliteral(
<!doctype html>
<html>
<head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Smart Parking</title>
<style>
body{font-family:sans-serif;background:#0d0d0d;color:#e6fff7;padding:12px;text-align:center}
.card{background:#1a1a1a;padding:12px;border-radius:8px;margin-bottom:10px;border:1px solid #333}
.val{font-size:1.3em;font-weight:bold;color:#00ffc8}
.occ{color:#ff4d4d} .free{color:#00ffc8}
</style>
</head>
<body>
<h2>Parking Monitor</h2>
<div class="card">
  <div>Slot Status</div>
  <div>1:<span id="s1">...</span> 2:<span id="s2">...</span> 3:<span id="s3">...</span></div>
</div>
<div class="card">
  <div>Charging</div>
  <div>Coil: <span id="coil">...</span></div>
  <div>Bat: <span id="bat">...</span>%</div>
  <div>Cost: ₹<span id="cost">0.00</span></div>
</div>
<div class="card">
  Rate: <input id="rate" style="width:50px"> <button onclick="setRate()">Set</button>
</div>
<script>
function update(){
  fetch('/api/status').then(r=>r.json()).then(d=>{
    document.getElementById('s1').innerHTML = d.slots[0]?'<span class="occ">OCC</span>':'<span class="free">F</span>';
    document.getElementById('s2').innerHTML = d.slots[1]?'<span class="occ">OCC</span>':'<span class="free">F</span>';
    document.getElementById('s3').innerHTML = d.slots[2]?'<span class="occ">OCC</span>':'<span class="free">F</span>';
    document.getElementById('coil').textContent = d.coil ? "ON" : "OFF";
    document.getElementById('bat').textContent = d.bat;
    document.getElementById('cost').textContent = d.cost.toFixed(2);
    if(document.activeElement.id!=='rate') document.getElementById('rate').value = d.rate.toFixed(2);
  });
}
function setRate(){
  let r = document.getElementById('rate').value;
  fetch('/setRate?r='+encodeURIComponent(r)).then(update);
}
setInterval(update,1000); update();
</script>
</body>
</html>
)rawliteral";

/* ===== WEB SERVER SETUP ===== */
void setupWebServer() {
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){
    request->send_P(200, "text/html", dashboard_html);
  });
  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *request){
    DynamicJsonDocument d(512);
    d["slots"][0] = slots[0].occupied; d["slots"][1] = slots[1].occupied; d["slots"][2] = slots[2].occupied;
    d["coil"] = coilOn; d["bat"] = batPercent; d["cost"] = currentCost; d["rate"] = rate_per_percent;
    String out; serializeJson(d, out);
    request->send(200, "application/json", out);
  });
  server.on("/setRate", HTTP_GET, [](AsyncWebServerRequest *request){
    if (request->hasParam("r")) rate_per_percent = request->getParam("r")->value().toFloat();
    request->send(200, "application/json", "{\"status\":\"ok\"}");
  });
  server.begin();
}

/* ===== SETUP ===== */
void setup() {
  Serial.begin(115200);
  
  // 1. RELAY SETUP (Active LOW)
  // To keep it OFF at startup, write HIGH before setting as OUTPUT
  digitalWrite(RELAY_PIN, HIGH); 
  pinMode(RELAY_PIN, OUTPUT);

  pinMode(IR_ENTRY_PIN, INPUT_PULLUP);
  pinMode(IR_EXIT_PIN, INPUT_PULLUP);
  pinMode(METAL_PIN, INPUT_PULLUP); // Use PULLUP to avoid floating noise
  pinMode(SAFETY_PIN, INPUT_PULLUP);

  pinMode(TRIG1, OUTPUT); pinMode(ECHO1, INPUT);
  pinMode(TRIG2, OUTPUT); pinMode(ECHO2, INPUT);
  pinMode(TRIG3, OUTPUT); pinMode(ECHO3, INPUT);

  lcd.init(); lcd.backlight();
  lcdLine(0, "System Init...");

  ESP32PWM::allocateTimer(0); ESP32PWM::allocateTimer(1);
  gateServo.setPeriodHertz(50);
  gateServo.attach(SERVO_PIN, 500, 2400);
  gateServo.write(ANGLE_CLOSE);

  connectToCarAP();

  wsClient.begin(carAP_IP, 80, "/ws");
  wsClient.onEvent([](WStype_t type, uint8_t * payload, size_t length){
    if (type == WStype_CONNECTED) { wsConnected = true; }
    else if (type == WStype_DISCONNECTED) { wsConnected = false; }
  });
  
  setupWebServer();

  lcdLine(0, "Smart Parking");
  lcdLine(1, "Ready");
  delay(1000);
  currentState = IDLE;
}

/* ===== MAIN LOOP ===== */
void loop() {
  wsClient.loop();
  unsigned long now = millis();

  // 1. ULTRASONIC READINGS
  // Added 30ms delays between sensors to prevent cross-talk errors
  slots[0].dist = readUltrasonicMedian(TRIG1, ECHO1); 
  delay(30); 
  slots[1].dist = readUltrasonicMedian(TRIG2, ECHO2);
  delay(30);
  slots[2].dist = readUltrasonicMedian(TRIG3, ECHO3);
  delay(30);
  
  for (int i=0; i<3; ++i) slots[i].occupied = (slots[i].dist < OCC_THRESH_CM);

  // 2. CHARGING LOGIC (Slot 1)
  if (slots[0].occupied && currentState != SHOW_BILL) {
    if (now - lastPollMillis >= POLL_INTERVAL) {
      pollCarStatus();
      lastPollMillis = now;
    }

    if (digitalRead(SAFETY_PIN) == LOW || batPercent >= 95.0f) {
      relaySet(false);
    } else {
      if (!coilOn) chargeStartCharged = batCharged;
      relaySet(true);
      float delta = batCharged - chargeStartCharged;
      if (delta < 0) delta = 0;
      currentCost = delta * rate_per_percent;
      pushCostToCar(currentCost);
    }
  } else {
    relaySet(false);
  }

  // 3. BILLING TRIGGER
  if (slot1Prev && !slots[0].occupied) {
    finalBill = currentCost;
    currentCost = 0.0;
    relaySet(false);
    currentState = SHOW_BILL;
    stateTimestamp = now;
    lcd.clear(); // Clear immediately for state change
  }
  slot1Prev = slots[0].occupied;

  // 4. EXIT PRIORITY
  if (digitalRead(IR_EXIT_PIN) == LOW && currentState != GATE_OPEN_EXIT) {
    currentState = GATE_OPEN_EXIT;
    stateTimestamp = now;
    gateServo.write(ANGLE_OPEN);
    lcd.clear();
  }

  // 5. STATE MACHINE
  switch (currentState) {
    case IDLE: {
      // Normal Idle Display
      if (slots[0].occupied) {
        // Option A: Show Charging info if Slot 1 is busy
        lcdLine(0, "S1:Charging...");
        lcdLine(1, "Cost: " + String((int)currentCost));
      } else {
        // Option B: Standard Status Layout (as requested)
        lcdLine(0, "Smart Parking");
        // Create string "1:F 2:F 3:F"
        String s = "1:";
        s += slots[0].occupied ? "O " : "F ";
        s += "2:";
        s += slots[1].occupied ? "O " : "F ";
        s += "3:";
        s += slots[2].occupied ? "O" : "F";
        lcdLine(1, s);
      }

      // Entry logic
      if (digitalRead(IR_ENTRY_PIN) == LOW) {
        if (entryLowStart == 0) entryLowStart = now;
        else if (now - entryLowStart >= 150) {
          currentState = VERIFYING_METAL;
          stateTimestamp = now;
          entryLowStart = 0;
          lcd.clear();
        }
      } else {
        entryLowStart = 0;
      }
      break;
    }

    case VERIFYING_METAL:
      lcdLine(0, "Object Detected");
      lcdLine(1, "Verifying Car...");
      
      // Wait 1.5s then check metal
      if (now - stateTimestamp > 1500) {
        if (metalDetected()) {
           // Metal Found
           lcdLine(0, "Car Detected");
           int s = suggestSlot();
           if (s == -1) {
             lcdLine(1, "Parking Full");
             delay(2000);
             currentState = IDLE;
             lcd.clear();
           } else {
             lcdLine(1, "Park Slot " + String(s));
             gateServo.write(ANGLE_OPEN);
             currentState = GATE_OPEN_ENTRY;
             stateTimestamp = now;
           }
        } else {
           // No Metal
           currentState = ACCESS_DENIED;
           stateTimestamp = now;
           lcd.clear();
        }
      }
      break;

    case ACCESS_DENIED:
      lcdLine(0, "ACCESS DENIED");
      lcdLine(1, "Not Metallic");
      if (now - stateTimestamp > 2000) {
        currentState = IDLE;
        lcd.clear();
      }
      break;

    case GATE_OPEN_ENTRY:
      if (now - stateTimestamp > 3000) {
        gateServo.write(ANGLE_CLOSE);
        currentState = IDLE;
        lcd.clear();
      }
      break;

    case GATE_OPEN_EXIT:
      lcdLine(0, "Exit Detected");
      lcdLine(1, "Goodbye!");
      if (now - stateTimestamp > 3000) {
        gateServo.write(ANGLE_CLOSE);
        currentState = IDLE;
        lcd.clear();
      }
      break;

    case SHOW_BILL:
      lcdLine(0, "Charging Done");
      lcdLine(1, "Pay: Rs " + String(finalBill, 2));
      if (now - stateTimestamp > 5000) {
        finalBill = 0.0;
        currentState = IDLE;
        lcd.clear();
      }
      break;

    default:
      currentState = IDLE;
      break;
  }
}
