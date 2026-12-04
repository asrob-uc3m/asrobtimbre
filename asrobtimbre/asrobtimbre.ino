/**
 * File: asrobtimbre.ino
 * Version: 2.2.0
 * Description: Sirve simultáneamente una página web en modo AP Wi-Fi y un servicio
 *              Bluetooth Low Energy (BLE) para accionar un timbre durante los horarios
 *              semanales configurados, exponiendo continuamente la hora interna del RTC.
 * Hardware: Arduino Nano 33 IoT (firmware NINA-W102 >= 3.0.0), RTC DS1302, zumbador piezoeléctrico
 * Required Libraries: WiFiNINA (>= 2.0.0), ArduinoBLE (>= 2.0.0), Rtc by Makuna
 */

#include <SPI.h>
#include <WiFiNINA.h>
#include <ArduinoBLE.h>
#include <ThreeWire.h>
#include <RtcDS1302.h>

// --- Configuración general ---
const char DEVICE_NAME[] = "asrobtimbre";

// UUIDs BLE (coinciden con src/services/ble.js en asrob-app)
const char* TIMBRE_SERVICE_UUID = "19b10000-e8f2-537e-4f6c-d104768a1214";
const char* BUZZER_CHAR_UUID    = "19b10001-e8f2-537e-4f6c-d104768a1214";
const char* STATUS_CHAR_UUID    = "19b10002-e8f2-537e-4f6c-d104768a1214";
const char* TIME_CHAR_UUID      = "19b10003-e8f2-537e-4f6c-d104768a1214";

// Configuración Wi-Fi ('true' = Punto de Acceso propio, 'false' = conectarse a una red existente)
const bool USE_AP_MODE = true;
char ssid[] = "asrobtimbre";
char pass[] = "asrobtimbre"; // Mínimo 8 caracteres en modo AP
int wifiStatus = WL_IDLE_STATUS;

// --- Configuración de pines ---
const int BUZZER_PIN  = 8;  // Zumbador piezoeléctrico
const int RTC_DAT_PIN = 3;  // DS1302 DAT / IO
const int RTC_CLK_PIN = 4;  // DS1302 CLK / SCLK
const int RTC_RST_PIN = 2;  // DS1302 RST / CE

// --- Configuración de horarios ---
struct TimeSlot {
  uint8_t dayOfWeek; // 0=domingo, 1=lunes, 2=martes, 3=miércoles, 4=jueves, 5=viernes, 6=sábado
  uint8_t startHour;
  uint8_t startMinute;
  uint8_t endHour;
  uint8_t endMinute;
};

const int NUM_SLOTS = 2;

TimeSlot meetingSlots[NUM_SLOTS] = {
  {3, 16, 0, 21, 0},   // miércoles: 16:00 a 21:00
  {5, 11, 0, 14, 0}    // viernes: 11:00 a 14:00
};

const char* DAYS_OF_WEEK[7] = {
  "domingo", "lunes", "martes", "miércoles", "jueves", "viernes", "sábado"
};

// --- Objetos ---
ThreeWire myWire(RTC_DAT_PIN, RTC_CLK_PIN, RTC_RST_PIN);
RtcDS1302<ThreeWire> rtc(myWire);

WiFiServer server(80);

BLEService timbreService(TIMBRE_SERVICE_UUID);
BLEByteCharacteristic buzzerCharacteristic(BUZZER_CHAR_UUID, BLEWrite);
BLEByteCharacteristic statusCharacteristic(STATUS_CHAR_UUID, BLERead | BLENotify);
BLEStringCharacteristic timeCharacteristic(TIME_CHAR_UUID, BLERead | BLENotify, 48);

// --- Temporizadores no bloqueantes ---
unsigned long lastBleTimeUpdateMs = 0;
unsigned long lastSerialTimePrintMs = 0;

// --- Manejadores de eventos BLE ---
void onBleConnected(BLEDevice central) {
  Serial.print("Cliente BLE conectado: ");
  Serial.println(central.address());
}

void onBleDisconnected(BLEDevice central) {
  Serial.print("Cliente BLE desconectado: ");
  Serial.println(central.address());
  BLE.advertise();
}

// --- Lectura protegida del RTC DS1302 frente a interrupciones SPI/BLE ---
RtcDateTime readRtcSafely() {
  RtcDateTime dt;
  for (int attempt = 0; attempt < 5; attempt++) {
    noInterrupts();
    dt = rtc.GetDateTime();
    interrupts();

    if (dt.IsValid() && dt.Year() >= 2026) {
      return dt;
    }
    delay(5);
  }
  return dt;
}

String formatDateTime(const RtcDateTime& dt) {
  char buffer[48];
  uint8_t dow = dt.DayOfWeek() < 7 ? dt.DayOfWeek() : 0;
  snprintf(buffer, sizeof(buffer), "%s (%u) %04u-%02u-%02u %02u:%02u:%02u",
           DAYS_OF_WEEK[dow],
           dow,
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

bool ringBuzzerIfAllowed() {
  RtcDateTime now = readRtcSafely();
  Serial.print("Evaluando horario con hora interna del Arduino: ");
  Serial.println(formatDateTime(now));

  if (now.IsValid() && now.Year() >= 2026 && isMeetingTime(now)) {
    tone(BUZZER_PIN, 1000, 1000);
    return true;
  }
  return false;
}

void setup() {
  Serial.begin(9600);
  while (!Serial && millis() < 5000);

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  // 1. Inicializar RTC DS1302
  Serial.println("Inicializando RTC DS1302...");
  rtc.Begin();

  RtcDateTime compiled = RtcDateTime(__DATE__, __TIME__);

  if (rtc.GetIsWriteProtected()) {
    rtc.SetIsWriteProtected(false);
  }
  if (!rtc.GetIsRunning()) {
    rtc.SetIsRunning(true);
  }

  RtcDateTime now = readRtcSafely();
  if (!now.IsValid() || now < compiled) {
    Serial.println("Actualizando RTC con la hora de compilación...");
    rtc.SetDateTime(compiled);
    now = readRtcSafely();
  }

  String initialTimeStr = formatDateTime(now);
  Serial.print("Hora interna del Arduino (RTC): ");
  Serial.println(initialTimeStr);

  // 2. Inicializar Wi-Fi
  if (WiFi.status() == WL_NO_MODULE) {
    Serial.println("Error de comunicación con el módulo NINA.");
    while (true);
  }

  if (USE_AP_MODE) {
    Serial.print("Creando Punto de Acceso Wi-Fi: ");
    Serial.println(ssid);

    wifiStatus = WiFi.beginAP(ssid, pass);
    if (wifiStatus != WL_AP_LISTENING) {
      Serial.println("Error al crear el Punto de Acceso.");
      while (true);
    }
    delay(5000);
    Serial.println("Punto de Acceso creado correctamente.");
  } else {
    while (wifiStatus != WL_CONNECTED) {
      Serial.print("Conectando a red Wi-Fi: ");
      Serial.println(ssid);
      wifiStatus = WiFi.begin(ssid, pass);
      delay(5000);
    }
    Serial.println("Wi-Fi conectado.");
  }

  server.begin();
  Serial.print("IP del servidor web: ");
  Serial.println(WiFi.localIP());

  // 3. Inicializar BLE (simultáneo con Wi-Fi en firmware NINA >= 3.0.0)
  if (!BLE.begin()) {
    Serial.println("Error al iniciar Bluetooth Low Energy.");
    while (true);
  }

  BLE.setLocalName(DEVICE_NAME);
  BLE.setDeviceName(DEVICE_NAME);
  BLE.setAdvertisedService(timbreService);

  timbreService.addCharacteristic(buzzerCharacteristic);
  timbreService.addCharacteristic(statusCharacteristic);
  timbreService.addCharacteristic(timeCharacteristic);
  BLE.addService(timbreService);

  buzzerCharacteristic.writeValue(0);
  statusCharacteristic.writeValue(0);
  timeCharacteristic.writeValue(initialTimeStr.c_str());

  BLE.setEventHandler(BLEConnected, onBleConnected);
  BLE.setEventHandler(BLEDisconnected, onBleDisconnected);

  BLE.advertise();
  Serial.print("Periférico BLE activo y anunciándose como: ");
  Serial.println(DEVICE_NAME);
}

void loop() {
  unsigned long currentMs = millis();

  // --- Actualizar y mostrar continuamente la hora interna del Arduino ---
  if (currentMs - lastBleTimeUpdateMs >= 1000) {
    lastBleTimeUpdateMs = currentMs;
    RtcDateTime now = readRtcSafely();
    String timeStr = formatDateTime(now);
    timeCharacteristic.writeValue(timeStr.c_str());

    if (currentMs - lastSerialTimePrintMs >= 5000) {
      lastSerialTimePrintMs = currentMs;
      Serial.print("Hora interna del Arduino (RTC): ");
      Serial.println(timeStr);
    }
  }

  // --- Atender Bluetooth Low Energy ---
  BLE.poll();

  if (buzzerCharacteristic.written()) {
    byte command = buzzerCharacteristic.value();
    if (command == 1) {
      if (ringBuzzerIfAllowed()) {
        statusCharacteristic.writeValue(1); // 1 = Timbre accionado
        Serial.println("Acción: Timbre ACCIONADO vía BLE");
      } else {
        statusCharacteristic.writeValue(2); // 2 = Bloqueado por horario
        Serial.println("Acción: Timbre BLOQUEADO vía BLE (fuera de horario)");
      }
    }
  }

  // --- Atender peticiones web Wi-Fi ---
  WiFiClient client = server.available();
  if (client) {
    String currentLine = "";
    String requestPath = "";
    unsigned long deadline = millis() + 1000;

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
                Serial.println("Acción: Timbre ACCIONADO vía Wi-Fi");
              } else {
                client.println("HTTP/1.1 403 Forbidden");
                client.println("Content-type:text/plain; charset=utf-8");
                client.println("Connection: close");
                client.println();
                client.println("Ignorado: Fuera del horario de reuniones configurado.");
                Serial.println("Acción: Timbre BLOQUEADO vía Wi-Fi (fuera de horario)");
              }
            } else if (requestPath.startsWith("GET /time")) {
              RtcDateTime now = readRtcSafely();
              client.println("HTTP/1.1 200 OK");
              client.println("Content-type:text/plain; charset=utf-8");
              client.println("Cache-Control: no-store");
              client.println("Connection: close");
              client.println();
              client.println(formatDateTime(now));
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

void serveHTML(WiFiClient& client) {
  RtcDateTime now = readRtcSafely();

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
  client.println("var dias = ['domingo','lunes','martes','miércoles','jueves','viernes','sábado'];");
  client.print("var arduinoMs = Date.UTC(");
  client.print(now.Year()); client.print(",");
  client.print(now.Month() - 1); client.print(",");
  client.print(now.Day()); client.print(",");
  client.print(now.Hour()); client.print(",");
  client.print(now.Minute()); client.print(",");
  client.print(now.Second()); client.println(");");

  client.println("function pad(n) { return n < 10 ? '0' + n : n; }");
  client.println("function renderArduinoClock() {");
  client.println("  var d = new Date(arduinoMs);");
  client.println("  var dow = d.getUTCDay();");
  client.println("  var txt = dias[dow] + ' (' + dow + ') ' + d.getUTCFullYear() + '-' + pad(d.getUTCMonth() + 1) + '-' + pad(d.getUTCDate()) + ' ' + pad(d.getUTCHours()) + ':' + pad(d.getUTCMinutes()) + ':' + pad(d.getUTCSeconds());");
  client.println("  document.getElementById('rtc-time').innerHTML = 'Hora del Arduino: ' + txt;");
  client.println("}");

  client.println("setInterval(function() { arduinoMs += 1000; renderArduinoClock(); }, 1000);");
  client.println("setInterval(function() {");
  client.println("  fetch('/time').then(r => r.text()).then(t => {");
  client.println("    var m = t.trim().match(/(\\d{4})-(\\d{2})-(\\d{2}) (\\d{2}):(\\d{2}):(\\d{2})/);");
  client.println("    if (m) { arduinoMs = Date.UTC(+m[1], +m[2]-1, +m[3], +m[4], +m[5], +m[6]); renderArduinoClock(); }");
  client.println("  }).catch(function(){});");
  client.println("}, 15000);");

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
