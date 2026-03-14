#include <WiFi.h>
#include <ESPmDNS.h>
#include <WiFiUdp.h>
#include <ArduinoOTA.h>
#include <WebServer.h>

// ================= CẤU HÌNH WIFI =================
const char* ssid = "ADMIN-PC 7145";
const char* password = "123489098";

WebServer server(80);

// ================= KHAI BÁO CHÂN GPIO =================
const int mq2Pin = 2;          // Cảm biến MQ-2
const int pmLedPin = 4;        // Chân LED của GP2Y1014AU
const int pmMeasurePin = 5;    // Chân OUT của GP2Y1014AU
const int ledGood = 7;         // Đèn Xanh - Không khí tốt
const int ledWarn = 8;         // Đèn Vàng - Bụi trung bình
const int ledDanger = 9;       // Đèn Đỏ - Ô nhiễm / Báo động Gas
const int mq135Pin = 13;       // Cảm biến MQ-135
const int buzzerPin = 20;      // Còi báo động

// ================= NGƯỠNG BÁO ĐỘNG =================
const int MQ2_THRESHOLD = 2000;   
const int MQ135_THRESHOLD = 2200; 

// ================= BIẾN QUẢN LÝ THỜI GIAN & TRẠNG THÁI =================
unsigned long dangerStartTime = 0; 
bool isAlarmMode = false;

// Biến cho Buzzer và WiFi
unsigned long previousBuzzerMillis = 0;
bool buzzerState = false;
unsigned long lastReconnectAttempt = 0;
unsigned long lastSensorReadTime = 0;

// Biến lưu trữ giá trị cảm biến
int mq2Value = 0;
int mq135Value = 0;
float dustDensity = 0;
String statusText = "Khởi động...";
String bgColor = "#2ecc71";

// ================= NỘI DUNG HTML (AJAX) =================
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE HTML><html>
<head>
  <meta charset='UTF-8'>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Giám Sát Môi Trường</title>
  <style>
    body { font-family: Arial; text-align: center; color: white; transition: background-color 0.5s; padding-top: 30px;}
    .card { background: rgba(255,255,255,0.9); padding: 20px; border-radius: 15px; display: inline-block; color: #333; min-width: 320px; box-shadow: 0 4px 8px rgba(0,0,0,0.2);}
    .alert { font-size: 24px; font-weight: bold; color: #ff0000; background: white; padding: 15px; border-radius: 10px; margin-bottom: 20px; display: none; animation: blink 0.5s infinite;}
    .val { font-weight: bold; color: #e74c3c; font-size: 1.2em;}
    hr { border: 1px solid #ddd; }
    @keyframes blink { 50% { opacity: 0; } }
  </style>
</head>
<body id="bdy" style="background-color: #2ecc71;">
  <h1>GIÁM SÁT MÔI TRƯỜNG ESP32-S3</h1>
  <div id="alertBox" class="alert">CẢNH BÁO RÒ RỈ KHÍ GAS/KHÓI!!!!</div>
  
  <div class="card">
    <h3>Bụi PM2.5: <span id="dustVal" class="val">0.0</span> µg/m³</h3>
    <h3>Chỉ số MQ2: <span id="mq2Val" class="val">0</span></h3>
    <h3>Chỉ số MQ135: <span id="mq135Val" class="val">0</span></h3>
    <hr>
    <h3>Trạng thái: <span id="statusVal" style="font-weight:bold;">TỐT</span></h3>
  </div>
 
<script>
setInterval(function() {
  var xhttp = new XMLHttpRequest();
  xhttp.onreadystatechange = function() {
    if (this.readyState == 4 && this.status == 200) {
      var data = JSON.parse(this.responseText);
      
      document.getElementById("dustVal").innerHTML = data.dust.toFixed(1);
      document.getElementById("mq2Val").innerHTML = data.mq2;
      document.getElementById("mq135Val").innerHTML = data.mq135;
      document.getElementById("statusVal").innerHTML = data.statusText;
      document.getElementById("bdy").style.backgroundColor = data.bgColor;
      
      var alertBox = document.getElementById("alertBox");
      if(data.isAlarm) {
        alertBox.style.display = "block";
      } else {
        alertBox.style.display = "none";
      }
    }
  };
  xhttp.open("GET", "/data", true);
  xhttp.send();
}, 1000);
</script>
</body>
</html>
)rawliteral";

// ================= HÀM XỬ LÝ WEB =================
void handleRoot() {
  server.send(200, "text/html", index_html);
}

void handleData() {
  String json = "{";
  json += "\"dust\":" + String(dustDensity) + ",";
  json += "\"mq2\":" + String(mq2Value) + ",";
  json += "\"mq135\":" + String(mq135Value) + ",";
  json += "\"statusText\":\"" + statusText + "\",";
  json += "\"bgColor\":\"" + bgColor + "\",";
  json += "\"isAlarm\":" + (isAlarmMode ? String("true") : String("false"));
  json += "}";
  server.send(200, "application/json", json);
}

// ================= HÀM ĐỌC CẢM BIẾN & XỬ LÝ LOGIC =================
void readSensors() {
  // 1. Đọc cảm biến bụi PM2.5 (GP2Y1014AU)
  digitalWrite(pmLedPin, LOW); 
  delayMicroseconds(280);
  float voMeasured = analogRead(pmMeasurePin);
  delayMicroseconds(40); 
  digitalWrite(pmLedPin, HIGH);
  delayMicroseconds(9680);
  
  // Tính toán mật độ bụi (ESP32 ADC 12-bit, tham chiếu 3.3V)
  float calcVoltage = voMeasured * (3.3 / 4095.0);
  dustDensity = (0.172 * calcVoltage - 0.1) * 1000;
  if (dustDensity < 0) dustDensity = 0;

  // 2. Đọc cảm biến khí MQ
  mq2Value = analogRead(mq2Pin);
  mq135Value = analogRead(mq135Pin);
 
  // 3. Logic Cảnh báo Gas: Vượt ngưỡng liên tục 7 giây (7000 ms)
  if (mq2Value > MQ2_THRESHOLD || mq135Value > MQ135_THRESHOLD) {
    if (dangerStartTime == 0) {
      dangerStartTime = millis(); 
    }
    
    if (millis() - dangerStartTime >= 7000) { 
      isAlarmMode = true;
    }
  } else {
    dangerStartTime = 0; 
    isAlarmMode = false;
  }
 
  // 4. Cập nhật Đèn LED và Giao Diện Web
  if (isAlarmMode) {
    // Trạng thái Báo động Gas (Ưu tiên cao nhất)
    digitalWrite(ledGood, LOW);
    digitalWrite(ledWarn, LOW);
    digitalWrite(ledDanger, HIGH); 
    
    statusText = "PHÁT HIỆN KHÍ GAS/KHÓI!";
    bgColor = "#000000"; 
  } else {
    // Hiển thị chất lượng không khí dựa trên PM2.5
    if (dustDensity <= 35) {
      digitalWrite(ledGood, HIGH); 
      digitalWrite(ledWarn, LOW);
      digitalWrite(ledDanger, LOW);
      
      statusText = "TỐT";
      bgColor = "#2ecc71"; 
    } 
    else if (dustDensity <= 150) {
      digitalWrite(ledGood, LOW);
      digitalWrite(ledWarn, HIGH); 
      digitalWrite(ledDanger, LOW);
      
      statusText = "CHÚ Ý (BỤI)";
      bgColor = "#f1c40f"; 
    } 
    else {
      digitalWrite(ledGood, LOW);
      digitalWrite(ledWarn, LOW);
      digitalWrite(ledDanger, HIGH); 
      
      statusText = "Ô NHIỄM BỤI";
      bgColor = "#e74c3c"; 
    }
  }
}

// ================= SETUP =================
void setup() {
  Serial.begin(115200);
  
  // Trễ 2 giây để ổn định nguồn cấp trước khi bật WiFi và khởi động cảm biến
  delay(2000); 
  
  analogReadResolution(12);
  
  pinMode(pmLedPin, OUTPUT);
  pinMode(buzzerPin, OUTPUT);
  pinMode(ledGood, OUTPUT);
  pinMode(ledWarn, OUTPUT);
  pinMode(ledDanger, OUTPUT);
  
  digitalWrite(pmLedPin, HIGH); // Tắt LED PM2.5 lúc nghỉ
  digitalWrite(buzzerPin, LOW);
  digitalWrite(ledGood, LOW);
  digitalWrite(ledWarn, LOW);
  digitalWrite(ledDanger, LOW);
 
  // Cấu hình WiFi
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
  Serial.println("\nWiFi OK! IP: " + WiFi.localIP().toString());
 
  // Cấu hình OTA
  ArduinoOTA.setHostname("ESP32-Smart-Air");
  ArduinoOTA.begin();
 
  // Khởi động WebServer
  server.on("/", handleRoot);
  server.on("/data", handleData); 
  server.begin();
}

// ================= LOOP =================
void loop() {
  // 1. Duy trì OTA và WebServer
  ArduinoOTA.handle();
  server.handleClient();
 
  // 2. Tự động kết nối lại WiFi (thử lại mỗi 5 giây)
  if (WiFi.status() != WL_CONNECTED) {
    digitalWrite(buzzerPin, LOW); 
    
    if (millis() - lastReconnectAttempt >= 5000) {
      lastReconnectAttempt = millis();
      WiFi.disconnect(); 
      WiFi.reconnect();
    }
    return; 
  }
 
  // 3. Đọc cảm biến mỗi 1 giây
  if (millis() - lastSensorReadTime >= 1000) {
    lastSensorReadTime = millis();
    readSensors();
  }
 
  // 4. Xử lý Còi (Buzzer)
  if (isAlarmMode) {
    if (millis() - previousBuzzerMillis >= 200) {
      previousBuzzerMillis = millis();
      buzzerState = !buzzerState;
      digitalWrite(buzzerPin, buzzerState);
    }
  } else {
    buzzerState = LOW;
    digitalWrite(buzzerPin, LOW);
  }
}