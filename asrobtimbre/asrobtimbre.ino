/**
 * File: ArduinoDoorbell.ino
 * Version: 2.1.0
 * Description: Simultaneously serves a Wi-Fi AP web page AND a Bluetooth Low Energy (BLE)
 *              service to trigger a buzzer during configured weekly meeting times.
 *              Uses a 3-wire DS1302 RTC module.
 * Hardware: Arduino Nano 33 IoT (NINA-W102 firmware 3.0.0+), DS1302 RTC, Piezo Buzzer
 * Required Libraries: WiFiNINA (>=2.0.0), ArduinoBLE (>=2.0.0), Rtc by Makuna
 */

#include <SPI.h>
#include <WiFiNINA.h>
#include <ArduinoBLE.h>
#include <ThreeWire.h>
#include <RtcDS1302.h>

// --- Configuration ---
const char DEVICE_NAME[] = "asrobtimbre";

// BLE UUIDs (must match src/services/ble.js in asrob-app)
const char* TIMBRE_SERVICE_UUID = "19b10000-e8f2-537e-4f6c-d104768a1214";
const char* BUZZER_CHAR_UUID    = "19b10001-e8f2-537e-4f6c-d104768a1214";
const char* STATUS_CHAR_UUID    = "19b10002-e8f2-537e-4f6c-d104768a1214";

// Wi-Fi Configuration ('true' = Access Point, 'false' = connect to existing Wi-Fi)
const bool USE_AP_MODE = true;
char ssid[] = "asrobtimbre";
char pass[] = "asrobtimbre"; // At least 8 characters for AP mode
int wifiStatus = WL_IDLE_STATUS;

// --- Pin Configuration ---
const int BUZZER_PIN  = 8;  // Piezo Buzzer
const int RTC_DAT_PIN = 3;  // DS1302 DAT / IO
const int RTC_CLK_PIN = 4;  // DS1302 CLK / SCLK
const int RTC_RST_PIN = 2;  // DS1302 RST / CE

// --- Time Slot Configuration ---
struct TimeSlot {
  uint8_t dayOfWeek; // 0=domingo, 1=lunes, 2=martes, 3=miércoles, 4=jueves, 5=viernes, 6=sábado
  uint8_t startHour;
  uint8_t startMinute;
  uint8_t endHour;
  uint8_t endMinute;
};

const int NUM_SLOTS = 2;

TimeSlot meetingSlots[NUM_SLOTS] = {
  {3, 16, 0, 21, 0},   // miércoles: 16:00 to 21:00
  {5, 11, 0, 14, 0}    // viernes: 11:00 to 14:00
};

const char* DAYS_OF_WEEK[7] = {
  "domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"
};

// --- Objects ---
ThreeWire myWire(RTC_DAT_PIN, RTC_CLK_PIN, RTC_RST_PIN);
RtcDS1302<ThreeWire> rtc(myWire);

WiFiServer server(80);

BLEService timbreService(TIMBRE_SERVICE_UUID);
BLEByteCharacteristic buzzerCharacteristic(BUZZER_CHAR_UUID, BLEWrite);
BLEByteCharacteristic statusCharacteristic(STATUS_CHAR_UUID, BLERead | BLENotify);

// --- BLE Event Handlers ---
void onBleConnected(BLEDevice central) {
  Serial.print("BLE client connected: ");
  Serial.println(central.address());
}

void onBleDisconnected(BLEDevice central) {
  Serial.print("BLE client disconnected: ");
  Serial.println(central.address());
  BLE.advertise();
}

void setup() {
  Serial.begin(9600);
  while (!Serial && millis() < 5000);

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  // 1. Initialize DS1302 RTC
  Serial.println("Initializing DS1302 RTC...");
  rtc.Begin();

  RtcDateTime compiled = RtcDateTime(__DATE__, __TIME__);

  if (rtc.GetIsWriteProtected()) {
    rtc.SetIsWriteProtected(false);
  }
  if (!rtc.GetIsRunning()) {
    rtc.SetIsRunning(true);
  }

  RtcDateTime now = rtc.GetDateTime();
  if (!rtc.IsDateTimeValid() || now < compiled) {
    Serial.println("Updating RTC to compile time...");
    rtc.SetDateTime(compiled);
    now = rtc.GetDateTime();
  }

  Serial.print("Current RTC Time: ");
  Serial.println(formatDateTime(now));

  // 2. Initialize Wi-Fi
  if (WiFi.status() == WL_NO_MODULE) {
    Serial.println("Communication with NINA module failed!");
    while (true);
  }

  if (USE_AP_MODE) {
    Serial.print("Creating Access Point named: ");
    Serial.println(ssid);

    wifiStatus = WiFi.beginAP(ssid, pass);
    if (wifiStatus != WL_AP_LISTENING) {
      Serial.println("Creating access point failed!");
      while (true);
    }
    delay(5000);
    Serial.println("Access Point created successfully.");
  } else {
    while (wifiStatus != WL_CONNECTED) {
      Serial.print("Connecting to Wi-Fi: ");
      Serial.println(ssid);
      wifiStatus = WiFi.begin(ssid, pass);
      delay(5000);
    }
    Serial.println("Wi-Fi connected.");
  }

  server.begin();
  Serial.print("Web server IP: ");
  Serial.println(WiFi.localIP());

  // 3. Initialize BLE (runs concurrently with Wi-Fi on NINA firmware 3.0.0+)
  if (!BLE.begin()) {
    Serial.println("Starting Bluetooth Low Energy failed!");
    while (true);
  }

  BLE.setLocalName(DEVICE_NAME);
  BLE.setDeviceName(DEVICE_NAME);
  BLE.setAdvertisedService(timbreService);

  timbreService.addCharacteristic(buzzerCharacteristic);
  timbreService.addCharacteristic(statusCharacteristic);
  BLE.addService(timbreService);

  buzzerCharacteristic.writeValue(0);
  statusCharacteristic.writeValue(0);

  BLE.setEventHandler(BLEConnected, onBleConnected);
  BLE.setEventHandler(BLEDisconnected, onBleDisconnected);

  BLE.advertise();
  Serial.print("BLE peripheral started. Advertising as: ");
  Serial.println(DEVICE_NAME);
}

void loop() {
  // --- Handle Bluetooth Low Energy ---
  BLE.poll();

  if (buzzerCharacteristic.written()) {
    byte command = buzzerCharacteristic.value();
    if (command == 1) {
      if (ringBuzzerIfAllowed()) {
        statusCharacteristic.writeValue(1); // 1 = Sounded
        Serial.println("Action: Buzzer SOUNDED via BLE");
      } else {
        statusCharacteristic.writeValue(2); // 2 = Blocked (outside meeting hours)
        Serial.println("Action: Buzzer BLOCKED via BLE (Outside meeting times)");
      }
    }
  }

  // --- Handle Wi-Fi Web Requests ---
  WiFiClient client = server.available();
  if (client) {
    String currentLine = "";
    String requestPath = "";
    unsigned long deadline = millis() + 1000; // Prevent stalled sockets from blocking BLE.poll()

    while (client.connected() && millis() < deadline) {
      if (client.available()) {
        char c = client.read();

        if (c == '\n') {
          if (currentLine.length() == 0) {
            if (requestPath.startsWith("GET /buzz")) {
              if (ringBuzzerIfAllowed()) {
                client.println("HTTP/1.1 200 OK");
                client.println("Content-type:text/plain; charset=utf-8");
                client.println("Connection: close");
                client.println();
                client.println("¡El timbre ha sonado correctamente!");
                Serial.println("Action: Buzzer SOUNDED via Wi-Fi");
              } else {
                client.println("HTTP/1.1 403 Forbidden");
                client.println("Content-type:text/plain; charset=utf-8");
                client.println("Connection: close");
                client.println();
                client.println("Ignorado: Fuera del horario de reuniones configurado.");
                Serial.println("Action: Buzzer BLOCKED via Wi-Fi (Outside meeting times)");
              }
            } else {
              serveHTML(client);
            }
            break;
          } else {
            if (currentLine.startsWith("GET ")) {
              requestPath = currentLine;
            }
            currentLine = "";
          }
        } else if (c != '\r') {
          currentLine += c;
        }
      }
    }
    client.flush();
    delay(20);
    client.stop();
  }
}

bool ringBuzzerIfAllowed() {
  RtcDateTime now = rtc.GetDateTime();
  if (isMeetingTime(now)) {
    tone(BUZZER_PIN, 1000, 1000);
    return true;
  }
  return false;
}

String formatDateTime(const RtcDateTime& dt) {
  char buffer[48];
  snprintf(buffer, sizeof(buffer), "%s (%u) %04u-%02u-%02u %02u:%02u:%02u",
           DAYS_OF_WEEK[dt.DayOfWeek()],
           dt.DayOfWeek(),
           dt.Year(),
           dt.Month(),
           dt.Day(),
           dt.Hour(),
           dt.Minute(),
           dt.Second());
  return String(buffer);
}

bool isMeetingTime(const RtcDateTime& now) {
  int currentDay = now.DayOfWeek();
  int currentMins = now.Hour() * 60 + now.Minute();

  for (int i = 0; i < NUM_SLOTS; i++) {
    if (currentDay == meetingSlots[i].dayOfWeek) {
      int startMins = meetingSlots[i].startHour * 60 + meetingSlots[i].startMinute;
      int endMins = meetingSlots[i].endHour * 60 + meetingSlots[i].endMinute;

      if (currentMins >= startMins && currentMins < endMins) {
        return true;
      }
    }
  }
  return false;
}

void serveHTML(WiFiClient& client) {
  RtcDateTime now = rtc.GetDateTime();

  client.println("HTTP/1.1 200 OK");
  client.println("Content-type:text/html; charset=utf-8");
  client.println("Connection: close");
  client.println();

  client.println("<!DOCTYPE html><html>");
  client.println("<head><meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">");
  client.println("<title>asrobtimbre</title>");
  client.println("<style>");
  client.println("body { font-family: Georgia, serif; text-align: center; margin: 0; padding: 30px 15px; background-color: #1b4d96; color: #111; }");
  client.println(".card { background-color: #ffffff; max-width: 520px; margin: 22px auto; padding: 28px 24px; border-radius: 16px; box-shadow: 0 6px 18px rgba(0,0,0,0.2); }");
  client.println("h1, h2 { color: #d96b38; font-weight: normal; margin-top: 0; margin-bottom: 18px; }");
  client.println(".subtitle { font-size: 16px; margin-bottom: 22px; }");
  client.println(".slot { font-size: 16px; font-weight: bold; margin: 8px 0; }");
  client.println("button { font-family: sans-serif; padding: 16px 36px; font-size: 18px; font-weight: bold; cursor: pointer; background-color: #d96b38; color: white; border: none; border-radius: 10px; box-shadow: 0 4px 6px rgba(0,0,0,0.18); }");
  client.println("button:active { background-color: #b85527; transform: translateY(2px); box-shadow: none; }");
  client.println("#status { margin-top: 20px; font-size: 16px; color: #111; }");
  client.println("#rtc-time { margin-top: 12px; font-size: 13px; color: #666; }");
  client.println("</style></head>");

  client.println("<body>");

  client.println("<div class=\"card\">");
  client.println("<h1>Horarios de reuniones</h1>");
  client.println("<div class=\"subtitle\">Solo está habilitado el timbre en los siguientes horarios:</div>");
  for (int i = 0; i < NUM_SLOTS; i++) {
    char slotBuf[48];
    snprintf(slotBuf, sizeof(slotBuf), "%s: %02u:%02u - %02u:%02u",
             DAYS_OF_WEEK[meetingSlots[i].dayOfWeek],
             meetingSlots[i].startHour, meetingSlots[i].startMinute,
             meetingSlots[i].endHour, meetingSlots[i].endMinute);
    client.print("<div class=\"slot\">");
    client.print(slotBuf);
    client.println("</div>");
  }
  client.println("</div>");

  client.println("<div class=\"card\">");
  client.println("<h2>Timbre</h2>");
  client.println("<button onclick=\"triggerBuzzer()\">Tocar timbre</button>");
  client.println("<div id=\"status\">Listo</div>");
  client.print("<div id=\"rtc-time\">Hora del Arduino: ");
  client.print(formatDateTime(now));
  client.println("</div>");
  client.println("</div>");

  client.println("<script>");
  client.println("function triggerBuzzer() {");
  client.println("  var statusDiv = document.getElementById('status');");
  client.println("  statusDiv.innerHTML = 'Enviando solicitud...';");
  client.println("  statusDiv.style.color = '#333';");
  client.println("  fetch('/buzz')");
  client.println("    .then(response => {");
  client.println("      if(response.ok) { statusDiv.style.color = 'green'; }");
  client.println("      else { statusDiv.style.color = 'red'; }");
  client.println("      return response.text();");
  client.println("    })");
  client.println("    .then(text => { statusDiv.innerHTML = text; })");
  client.println("    .catch(err => { statusDiv.innerHTML = 'Error de red'; statusDiv.style.color = 'red'; });");
  client.println("}");
  client.println("</script>");

  client.println("</body></html>");
  client.println();
}
