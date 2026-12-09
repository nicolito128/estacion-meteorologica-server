/******************************************************
  Estación Meteorológica - Proyecto IoT
******************************************************/

#include <WiFi.h>
#include <DHT_N128.h>

#include <Wire.h>
#include <SPI.h>
#include <Adafruit_BMP280.h>

// PINS
#define PIN_DHT22 15
#define PIN_CJMCU 2
#define PIN_ANEMOMETRO 34

// Sea Level
// Elevación de Gral Guemes sobre el nivel del mar
#define ELEVATION 695

// Access Point: el ESP32 actua como un router virtual para conectarnos
#define AP_SSID "AP_ESTACION_METEOROLOGICA_GUEMES"
#define AP_PASSWORD "12345678"
#define TIMEOUT_LIMIT_MILLIS 600000

// Credenciales para conectarse a una Red WiFi común
String sta_ssid = "SSID";
String sta_password = "PASSWORD";
String remote_server_addr = "127.0.0.1";
String remote_server_port = "8080";

// Crearemos un servidor web que escuche en el puerto 80
WiFiServer server(80);

// Lector del DHT22
DHT dht(PIN_DHT22, DHTSensorType::DHT22);

// Guardaremos temporalmente las peticiones de los clientes
String request;

// Auxiliares
IPAddress AP_IP, STA_IP;

// Controlamos el timeout entre recoleccion y envio de datos
unsigned long last_timeout;

// DHT22
typedef struct {
  float rh;
  float temp;
} StatusDHT;

StatusDHT status_dht = {NAN, NAN};

// BMP 280
sensors_event_t pressure_event;
Adafruit_BMP280 bmp;
//Adafruit_Sensor *bmp_temp = bmp.getTemperatureSensor();
Adafruit_Sensor *bmp_pressure = bmp.getPressureSensor();

float sea_level = 0.0;

// CJMCU
float uv_voltage = 0.0;
float uv_intensity = 0.0;

// Anemometro
int anem_value = 0;
float anem_velocity = 0.0;

/* Cabeceras de funciones */
String mainPage();
String getParam(String line, const char *param);

void handleClient(WiFiClient client);
void sendHTML(WiFiClient client, String content);

void sta_connect();

void collectDHT();
void collectBMP();
void collectCJMCU();
void collectAnemometro();

void handleSending();

String httpGet(const char* host, uint16_t port, const char* path);
String httpPost(const char* host, uint16_t port, const char* path, const String& payload, const char* contentType = "application/json");

void setup_wifi() {
  WiFi.mode(WIFI_AP_STA);

  sta_connect();

  Serial.println("Configurando AP (Access Point)");
  bool ok = WiFi.softAP(AP_SSID, AP_PASSWORD);

  if (ok) {
    AP_IP = WiFi.softAPIP();
    Serial.print("AP IP address: ");
    Serial.println(AP_IP);
  }

  server.begin();
  last_timeout = millis();
}

void setup_dht() {
  Serial.println("Configurando sensor DHT22");
  dht.begin();
}

void setup_bmp() {
  Serial.println("Configurando sensor BMP 280");
  unsigned status;
  //status = bmp.begin(BMP280_ADDRESS_ALT, BMP280_CHIPID);
  status = bmp.begin(0x76);
  if (!status) {
    Serial.println(F("Could not find a valid BMP280 sensor, check wiring or "
                      "try a different address!"));
    Serial.print("SensorID was: 0x"); Serial.println(bmp.sensorID(),16);
    Serial.print("        ID of 0xFF probably means a bad address, a BMP 180 or BMP 085\n");
    Serial.print("   ID of 0x56-0x58 represents a BMP 280,\n");
    Serial.print("        ID of 0x60 represents a BME 280.\n");
    Serial.print("        ID of 0x61 represents a BME 680.\n");
    while (1) delay(10);
  }

  /* Default settings from datasheet. */
  bmp.setSampling(Adafruit_BMP280::MODE_NORMAL,     /* Operating Mode. */
                  Adafruit_BMP280::SAMPLING_X2,     /* Temp. oversampling */
                  Adafruit_BMP280::SAMPLING_X16,    /* Pressure oversampling */
                  Adafruit_BMP280::FILTER_X16,      /* Filtering. */
                  Adafruit_BMP280::STANDBY_MS_500); /* Standby time. */
}

void setup_cjmcu() {
  Serial.println("Configurando sensor UV (CJMCU)");
  pinMode(PIN_CJMCU, OUTPUT);
  digitalWrite(PIN_CJMCU, LOW);
}

void setup_anemometro() {
  Serial.println("Configurando Anemometro");
  pinMode(PIN_ANEMOMETRO, INPUT);
}

void setup() {
  Serial.begin(921600);
  while ( !Serial ) delay(100);

  Serial.flush();
  Serial.println();

  analogReadResolution(12);

  setup_dht();
  setup_bmp();
  setup_cjmcu();
  setup_anemometro();
  setup_wifi();
}

void loop() {
  if (millis() - last_timeout > TIMEOUT_LIMIT_MILLIS) {
    Serial.println("Realizando una medicion.");
    collectDHT();
    collectBMP();
    collectCJMCU();
    collectAnemometro();
    handleSending();
    last_timeout = millis();
  }

  // Escuchamos las peticiones de los clientes
  WiFiClient client = server.available();
  if (client) {
    Serial.println("Escuchando a un nuevo cliente.");
    handleClient(client);
  }

  delayMicroseconds(10);
}

void collectDHT() {
  status_dht.rh = dht.readHumidity();
  status_dht.temp = dht.readTemperature();
}

void collectBMP() {
  bmp_pressure->getEvent(&pressure_event);
  sea_level = bmp.readAltitude();
}

void collectCJMCU() {
  int value = analogRead(PIN_CJMCU);
  uv_voltage = value * (3.3 / 1023.0);
  uv_intensity = uv_voltage * 100.0;
}

float volt_to_vel(int pin) {
  anem_value = analogRead(pin);
  float mV = anem_value * (3300.0 / 1023.0);

  float velocity = (0.0541 * mV) - 5.093;
  if (velocity < 0) {
    velocity = 0;
  }

  return velocity;
}

void collectAnemometro() {
  anem_velocity = volt_to_vel(PIN_ANEMOMETRO);
}

void handleSending() {
  if (WiFi.status() != WL_CONNECTED) return;
  Serial.println("Iniciando comunicacion con el servidor.");

  const char *host = remote_server_addr.c_str();
  uint16_t port = (uint16_t)(remote_server_port.toInt());
  String path, payload, res;

  if (!isnan(status_dht.temp)) {
    Serial.println("Sending temperature...");

    path = "/measurements/temperature";
    payload = "{\"value\":" + String(status_dht.temp) + "}";
    Serial.print("Payload: "); Serial.println(payload);

    res = httpPost(host, port, path.c_str(), payload, "application/json");
    Serial.println(res);
  }

  if (!isnan(status_dht.rh) && status_dht.rh > 0) {
    Serial.println("Sending relative humidity...");

    path = "/measurements/humidity";
    payload = "{\"value\":" + String(status_dht.rh) + "}";
    Serial.print("Payload: "); Serial.println(payload);

    res = httpPost(host, port, path.c_str(), payload, "application/json");
    Serial.println(res);
  }

  if (!isnan(pressure_event.pressure) && pressure_event.pressure > 0) {
    Serial.println("Sending pressure...");

    path = "/measurements/pressure";
    payload = "{\"value\":" + String(pressure_event.pressure) + "}";
    Serial.print("Payload: "); Serial.println(payload);

    res = httpPost(host, port, path.c_str(), payload, "application/json");
    Serial.println(res);
  }

  if (sea_level > 0.0) {
    Serial.println("Sending sea level...");

    path = "/measurements/sea-level";
    payload = "{\"value\":" + String(sea_level) + "}";
    Serial.print("Payload: "); Serial.println(payload);

    res = httpPost(host, port, path.c_str(), payload, "application/json");
    Serial.println(res);
  }

  if (uv_intensity > 0.0) {
    Serial.println("Sending UV intensity...");

    path = "/measurements/uv";
    payload = "{\"value\":" + String(uv_intensity) + "}";
    Serial.print("Payload: "); Serial.println(payload);

    res = httpPost(host, port, path.c_str(), payload, "application/json");
    Serial.println(res);
  }

  if (anem_velocity > 0.0) {
    Serial.println("Sending Wind Speed...");

    path = "/measurements/wind-speed";
    payload = "{\"value\":" + String(anem_velocity) + "}";
    Serial.print("Payload: "); Serial.println(payload);

    res = httpPost(host, port, path.c_str(), payload, "application/json");
    Serial.println(res);
  }
}

String httpPost(const char* host, uint16_t port, const char* path, const String& payload, const char* contentType) {
  WiFiClient client;
  String response = "";

  if (!client.connect(host, port)) {
    Serial.print("No se pudo conectar a ");
    Serial.print(host);
    Serial.print(":");
    Serial.println(port);
    return "Connection failed";
  }

  client.print(String("POST ") + path + " HTTP/1.1\r\n" +
               "Host: " + host + "\r\n" +
               "Content-Type: " + contentType + "\r\n" +
               "Content-Length: " + payload.length() + "\r\n" +
               "Connection: close\r\n\r\n" +
               payload);

  unsigned long timeout = millis();
  while (client.connected() && millis() - timeout < 5000) {
    while (client.available()) {
      String line = client.readStringUntil('\n');
      response += line + "\n";
      timeout = millis();
    }
  }
  client.stop();
  return response;
}

String httpGet(const char* host, uint16_t port, const char* path) {
  WiFiClient client;
  String response = "";

  if (!client.connect(host, port)) {
    Serial.print("No se pudo conectar a ");
    Serial.print(host);
    Serial.print(":");
    Serial.println(port);
    return "Connection failed";
  }

  // Enviamos una petición GET
  client.print(String("GET ") + path + " HTTP/1.1\r\n" +
               "Host: " + host + "\r\n" +
               "Connection: close\r\n\r\n");

  // Leemos la respuesta
  unsigned long timeout = millis();
  while (client.connected() && millis() - timeout < 5000) {
    while (client.available()) {
      String line = client.readStringUntil('\n');
      response += line + "\n";
      timeout = millis();
    }
  }
  client.stop();
  return response;
}

void handleClient(WiFiClient client) {
  while (client.connected()) {
    if (client.available()) {
      char c = client.read();
      request += c;

      if (request.endsWith("\r\n")) {
        if (request.startsWith("GET /config?")) {
          sta_ssid = getParam(request, "ssid");
          sta_password = getParam(request, "pass");
          remote_server_addr = getParam(request, "serverAddr");
          remote_server_port = getParam(request, "serverPort");
          sta_connect();
        }

        sendHTML(client, mainPage());
        break;
      }
    }
  }

  delay(1);
  request = "";
}

void sta_connect() {
  if (sta_ssid.length() > 0 && sta_password.length() > 0) {
    WiFi.begin(sta_ssid, sta_password);
    while (WiFi.status() != WL_CONNECTED) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();
    STA_IP = WiFi.localIP();
    Serial.print("Station Local IP: "); Serial.println(STA_IP.toString());
  }
}

String getParam(String line, const char *param) {
  // Busca el inicio del query string '?'
  int q = line.indexOf("?");
  if (q < 0) return "";

  // Busca el inicio de "param="
  String key = String(param) + "=";

  int idx = line.indexOf(key, q + 1);  // Solo después del "?"
  if (idx < 0) return "";

  // La posición donde empieza el valor
  int valStart = idx + key.length();
  int valEnd = line.indexOf("&", valStart);
  if (valEnd < 0) valEnd = line.indexOf(" ", valStart);  // Termina con espacio o fin de línea
  if (valEnd < 0) valEnd = line.length();

  return line.substring(valStart, valEnd);
}

void sendHTML(WiFiClient client, String content) {
  client.println("HTTP/1.1 200 OK");
  client.println("Content-Type: text/html");
  client.println("Connection: close");
  client.println();
  client.println(content);
}

String mainPage() {
  String html = "<!DOCTYPE html><html lang=\"es\"><head>";
  html += "<meta charset=\"utf-8\">";
  html += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">";
  html += "<title>Configuración de Estación Meteorológica Güemes</title>";
  html += "</head><body>";
  html += "<h1>Configuración de Estación Meteorológica Güemes</h1>";

  if (sta_ssid.length() > 0) {
    html += "<p><strong>Wi-Fi Local: </strong> <em>" + sta_ssid + "</em></p>";
  } else {
    html += "<p><strong>Wi-Fi Local: </strong> <em>no definido</em></p>";
  }

  html += "<p><strong>Local IP: </strong> <em>" + STA_IP.toString() + "</em></p>";

  if (remote_server_addr.length() > 0 && remote_server_port.length() > 0) {
    html += "<p><strong>Servidor remoto: </strong> <em>" + remote_server_addr + ":" + remote_server_port + "</em></p>";
  } else {
    html += "<p><strong>Servidor remoto: </strong> <em>no definido</em></p>";
  }

  html += "<form action='/config'><fieldset><legend>Configuración</legend>";
  html += "<p><label for='ssid'>SSID: </label><input type='text' name='ssid' id='ssid' placeholder='Local-WiFi-Name' required></p>";
  html += "<p><label for='pass'>Contraseña: </label><input type='password' name='pass' id='pass' placeholder='**********' required></p>";
  html += "<p><label for='serverAddr'>Addr Servidor: </label><input type='text' name='serverAddr' id='serverAddr' placeholder='127.0.0.1' required></p>";
  html += "<p><label for='serverPort'>Port Servidor: </label><input type='text' name='serverPort' id='serverPort' placeholder='8080' value='8080' required></p>";
  html += "<p><input type='submit' value='Actualizar'></p>";
  html += "</fieldset></form>";
  html += "</body></html>";
  return html;
}
