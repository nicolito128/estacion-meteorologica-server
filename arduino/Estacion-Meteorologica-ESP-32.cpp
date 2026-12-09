/******************************************************
  Estación Meteorológica - Proyecto IoT
******************************************************/

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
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
#define AP_PASSWORD "12345678"  // contraseña por defecto; se puede cambiar desde la página de configuración
#define TIMEOUT_LIMIT_MILLIS 600000
#define FIRST_MEASUREMENT_DELAY_MILLIS 5000   // primera medición poco después de arrancar
#define STA_CONNECT_TIMEOUT_MILLIS 15000      // máximo de espera al conectar al WiFi
#define STA_RETRY_MILLIS 60000                // reintento de conexión si no hay WiFi (solo con el AP sin clientes)
#define CLIENT_TIMEOUT_MILLIS 2000            // máximo de espera a un cliente de la página de configuración
#define ANEM_SAMPLES 15                       // lecturas del anemómetro para calcular la mediana

// Credenciales para conectarse a una Red WiFi común
// Estos valores son los de fábrica: la configuración guardada en memoria flash (loadConfig) los reemplaza.
String sta_ssid = "SSID";
String sta_password = "PASSWORD";
// Servidor real: detrás de Cloudflare, que exige HTTPS (puerto 443). Para un servidor local usar su IP y 8080.
String remote_server_addr = "estacion.n128.xyz";
String remote_server_port = "443";
String ap_password = AP_PASSWORD;

// Configuración persistente (sobrevive a reinicios y cortes de luz)
Preferences prefs;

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
unsigned long last_sta_retry = 0;
bool sta_trying = false;
unsigned long sta_try_start = 0;
String default_sig;  // firma de los valores escritos en el código (ver loadConfig)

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
bool bmp_ok = false;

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

bool sta_connect();
void staWatchdog();
void loadConfig();
void saveConfig();
String urlDecode(const String &s);
String htmlEscape(const String &s);
void setup_bmp();

void collectDHT();
void collectBMP();
void collectCJMCU();
void collectAnemometro();

void handleSending();

String httpGet(const char* host, uint16_t port, const char* path);
String httpPost(const char* host, uint16_t port, const char* path, const String& payload, const char* contentType = "application/json");
bool sendMeasurement(const char* host, uint16_t port, const char* path, float value);

void setup_wifi() {
  loadConfig();
  WiFi.mode(WIFI_AP_STA);

  // Sin reconexión automática del core: si el WiFi local no está disponible, reintentaría en bucle
  // y cada intento escanea canales, lo que deja al AP inaccesible. staWatchdog() reintenta con criterio.
  WiFi.setAutoReconnect(false);

  // El AP se levanta primero: así la estación siempre se puede configurar,
  // aunque las credenciales del WiFi local sean incorrectas.
  Serial.println("Configurando AP (Access Point)");
  bool ok = WiFi.softAP(AP_SSID, ap_password.c_str());

  if (ok) {
    AP_IP = WiFi.softAPIP();
    Serial.print("AP IP address: ");
    Serial.println(AP_IP);
  }

  server.begin();
  sta_connect();

  // La primera medición ocurre poco después de arrancar, no tras el intervalo completo
  last_timeout = millis() - TIMEOUT_LIMIT_MILLIS + FIRST_MEASUREMENT_DELAY_MILLIS;
}

void setup_dht() {
  Serial.println("Configurando sensor DHT22");
  dht.begin();
}

void setup_bmp() {
  Serial.println("Configurando sensor BMP 280");
  bmp_ok = bmp.begin(0x76);
  if (!bmp_ok) {
    Serial.println(F("Could not find a valid BMP280 sensor, check wiring or "
                      "try a different address!"));
    Serial.print("SensorID was: 0x"); Serial.println(bmp.sensorID(),16);
    Serial.print("        ID of 0xFF probably means a bad address, a BMP 180 or BMP 085\n");
    Serial.print("   ID of 0x56-0x58 represents a BMP 280,\n");
    Serial.print("        ID of 0x60 represents a BME 280.\n");
    Serial.print("        ID of 0x61 represents a BME 680.\n");
    Serial.println("Se continua sin el BMP280; se reintentara en la proxima medicion.");
    return;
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

  // Si no hay WiFi local, reintentamos sin bloquear el resto del programa
  staWatchdog();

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
  if (!bmp_ok) setup_bmp();  // reintenta por si el sensor se conectó después
  if (!bmp_ok) {
    pressure_event.pressure = 0;  // no se envía (ver handleSending)
    sea_level = 0.0;
    return;
  }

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

// Mediana de varias lecturas: descarta los picos de ruido del ADC.
// La conversión de voltaje a velocidad (volt_to_vel) no cambia.
void collectAnemometro() {
  float samples[ANEM_SAMPLES];
  for (int i = 0; i < ANEM_SAMPLES; i++) {
    float v = volt_to_vel(PIN_ANEMOMETRO);
    int j = i;
    while (j > 0 && samples[j - 1] > v) {  // ordenamiento por inserción
      samples[j] = samples[j - 1];
      j--;
    }
    samples[j] = v;
    delay(10);
  }
  anem_velocity = samples[ANEM_SAMPLES / 2];
}

// Envía una medición. Reintenta una vez si falló la conexión o el servidor (5xx);
// no reintenta si el servidor la rechazó (4xx, p. ej. valor fuera de rango).
// El formato de la petición no cambia: POST <path> con {"value": N}.
bool sendMeasurement(const char* host, uint16_t port, const char* path, float value) {
  String payload = "{\"value\":" + String(value) + "}";
  Serial.print("Sending "); Serial.print(path); Serial.print(" payload: "); Serial.println(payload);

  for (int attempt = 1; attempt <= 2; attempt++) {
    String res = httpPost(host, port, path, payload, "application/json");

    int status = 0;
    if (res.startsWith("HTTP/")) status = res.substring(res.indexOf(' ') + 1).toInt();

    if (status == 200) {
      Serial.println("OK");
      return true;
    }
    if (status >= 300 && status < 400) {
      Serial.print("El servidor redirige ("); Serial.print(status);
      Serial.println("): exige HTTPS. Usar el puerto 443 en la configuracion.");
      return false;
    }
    if (status >= 400 && status < 500) {
      Serial.print("Servidor rechazo la medicion ("); Serial.print(status); Serial.println("), no se reintenta.");
      return false;
    }

    Serial.print("Fallo el envio, estado "); Serial.print(status);
    Serial.print(" (intento "); Serial.print(attempt); Serial.println("/2)");
    if (attempt < 2) delay(2000);
  }
  return false;
}

void handleSending() {
  if (WiFi.status() != WL_CONNECTED) return;
  Serial.println("Iniciando comunicacion con el servidor.");

  const char *host = remote_server_addr.c_str();
  uint16_t port = (uint16_t)(remote_server_port.toInt());
  if (port == 0) return;

  if (!isnan(status_dht.temp)) {
    sendMeasurement(host, port, "/measurements/temperature", status_dht.temp);
  }

  if (!isnan(status_dht.rh) && status_dht.rh > 0) {
    sendMeasurement(host, port, "/measurements/humidity", status_dht.rh);
  }

  if (!isnan(pressure_event.pressure) && pressure_event.pressure > 0) {
    sendMeasurement(host, port, "/measurements/pressure", pressure_event.pressure);
  }

  if (sea_level > 0.0) {
    sendMeasurement(host, port, "/measurements/sea-level", sea_level);
  }

  if (uv_intensity > 0.0) {
    sendMeasurement(host, port, "/measurements/uv", uv_intensity);
  }

  if (anem_velocity > 0.0) {
    sendMeasurement(host, port, "/measurements/wind-speed", anem_velocity);
  }
}

// Con el puerto 443 se usa HTTPS; con cualquier otro, HTTP plano (servidor local).
// El certificado no se valida (setInsecure): el ESP32 no tiene reloj y validarlo exigiría NTP.
String httpPost(const char* host, uint16_t port, const char* path, const String& payload, const char* contentType) {
  bool tls = (port == 443);
  WiFiClientSecure secure;
  WiFiClient plain;
  WiFiClient &client = tls ? static_cast<WiFiClient&>(secure) : plain;
  String response = "";

  if (tls) secure.setInsecure();

  if (!(tls ? secure.connect(host, port, 10000) : plain.connect(host, port))) {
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

  // Con TLS la conexión puede figurar cerrada con datos todavía por leer
  unsigned long timeout = millis();
  while ((client.connected() || client.available()) && millis() - timeout < 5000) {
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

// Mensaje a mostrar en la página de configuración tras guardar
String config_msg = "";

// Los valores escritos en el código (arriba) son los de fábrica. Si se editan y se vuelve a cargar el
// firmware, mandan ellos: se detecta comparando una firma guardada junto con la configuración.
// Si el código no cambió, manda lo guardado desde la página de configuración.
void loadConfig() {
  default_sig = sta_ssid + "|" + sta_password + "|" + remote_server_addr + "|" + remote_server_port + "|" + ap_password;

  prefs.begin("estacion", false);
  if (prefs.getString("defSig", "") != default_sig) {
    prefs.end();
    Serial.println("Usando la configuracion del codigo.");
    return;
  }

  sta_ssid = prefs.getString("ssid", sta_ssid);
  sta_password = prefs.getString("pass", sta_password);
  remote_server_addr = prefs.getString("addr", remote_server_addr);
  remote_server_port = prefs.getString("port", remote_server_port);
  String ap = prefs.getString("apPass", ap_password);
  if (ap.length() >= 8) ap_password = ap;  // el AP exige al menos 8 caracteres
  prefs.end();
}

void saveConfig() {
  prefs.begin("estacion", false);
  prefs.putString("ssid", sta_ssid);
  prefs.putString("pass", sta_password);
  prefs.putString("addr", remote_server_addr);
  prefs.putString("port", remote_server_port);
  prefs.putString("apPass", ap_password);
  prefs.putString("defSig", default_sig);
  prefs.end();
}

// Aplica los parámetros de /config?... Los campos vacíos no modifican nada.
// Devuelve true si cambió la contraseña del AP (hay que reiniciar el AP para aplicarla).
bool applyConfig(const String &req) {
  bool ap_changed = false;
  String v;

  v = getParam(req, "ssid");
  if (v.length() > 0) sta_ssid = v;

  v = getParam(req, "pass");
  if (v.length() > 0) sta_password = v;

  v = getParam(req, "serverAddr");
  if (v.length() > 0) remote_server_addr = v;

  v = getParam(req, "serverPort");
  long port = v.toInt();
  if (port > 0 && port < 65536) remote_server_port = String(port);

  v = getParam(req, "apPass");
  if (v.length() > 0) {
    if (v.length() < 8 || v.length() > 63) {
      config_msg = "La contraseña del AP debe tener entre 8 y 63 caracteres: no se cambió.";
    } else if (v != ap_password) {
      ap_password = v;
      ap_changed = true;
    }
  }

  saveConfig();
  return ap_changed;
}

void handleClient(WiFiClient client) {
  bool ap_changed = false;
  bool wifi_changed = false;
  unsigned long start = millis();

  // Con timeout: un cliente que conecta y no envía nada no puede bloquear la estación
  while (client.connected() && millis() - start < CLIENT_TIMEOUT_MILLIS && request.length() < 2048) {
    if (client.available()) {
      char c = client.read();
      request += c;

      if (request.endsWith("\r\n")) {
        if (request.startsWith("GET /config?")) {
          ap_changed = applyConfig(request);
          wifi_changed = true;
          if (config_msg.length() == 0) config_msg = "Configuración guardada.";
        }

        sendHTML(client, mainPage());
        break;
      }
    }
  }

  delay(1);
  client.stop();
  request = "";

  // Se aplica después de responder: reconectar el WiFi o reiniciar el AP corta la conexión del cliente
  if (wifi_changed) sta_connect();
  if (ap_changed) WiFi.softAP(AP_SSID, ap_password.c_str());
}

const char* wifiStatusName(wl_status_t st) {
  switch (st) {
    case WL_NO_SSID_AVAIL:  return "SSID no encontrado (revisar el nombre y que sea una red de 2.4 GHz)";
    case WL_CONNECT_FAILED: return "fallo de autenticacion (revisar la contrasena)";
    case WL_CONNECTION_LOST: return "conexion perdida";
    default:                return "sin conexion";
  }
}

// Conecta al WiFi local con un tiempo máximo de espera. Devuelve true si se conectó.
bool sta_connect() {
  if (sta_ssid.length() == 0 || sta_password.length() == 0) return false;

  Serial.print("Conectando a "); Serial.println(sta_ssid);
  sta_trying = false;
  WiFi.begin(sta_ssid.c_str(), sta_password.c_str());

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < STA_CONNECT_TIMEOUT_MILLIS) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();

  last_sta_retry = millis();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.print("No se pudo conectar: "); Serial.println(wifiStatusName(WiFi.status()));
    WiFi.disconnect();  // deja de escanear canales: libera la radio para el AP
    return false;
  }

  STA_IP = WiFi.localIP();
  Serial.print("Station Local IP: "); Serial.println(STA_IP.toString());
  return true;
}

// Mantiene la conexión al WiFi local sin perjudicar al AP. Mientras el ESP32 busca o reintenta
// conectarse, la radio salta de canal y el AP deja de ser accesible. Por eso solo se intenta
// cuando nadie está conectado al AP, y el intento se abandona al vencer el timeout o si alguien
// se conecta al AP.
void staWatchdog() {
  if (WiFi.status() == WL_CONNECTED) {
    sta_trying = false;
    return;
  }
  if (sta_ssid.length() == 0 || sta_password.length() == 0) return;

  if (sta_trying) {
    if (millis() - sta_try_start > STA_CONNECT_TIMEOUT_MILLIS || WiFi.softAPgetStationNum() > 0) {
      WiFi.disconnect();
      sta_trying = false;
      last_sta_retry = millis();
    }
    return;
  }

  if (millis() - last_sta_retry > STA_RETRY_MILLIS && WiFi.softAPgetStationNum() == 0) {
    WiFi.begin(sta_ssid.c_str(), sta_password.c_str());
    sta_trying = true;
    sta_try_start = millis();
  }
}

String urlDecode(const String &s) {
  String out;
  out.reserve(s.length());
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '+') {
      out += ' ';
    } else if (c == '%' && i + 2 < s.length() && isxdigit(s[i + 1]) && isxdigit(s[i + 2])) {
      char hex[3] = {s[i + 1], s[i + 2], 0};
      out += (char)strtol(hex, NULL, 16);
      i += 2;
    } else {
      out += c;
    }
  }
  return out;
}

String htmlEscape(const String &s) {
  String out;
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else if (c == '\'') out += "&#39;";
    else out += c;
  }
  return out;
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

  // Los valores llegan codificados (%40, +, etc.)
  return urlDecode(line.substring(valStart, valEnd));
}

void sendHTML(WiFiClient client, String content) {
  client.println("HTTP/1.1 200 OK");
  client.println("Content-Type: text/html; charset=utf-8");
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

  if (config_msg.length() > 0) {
    html += "<p><strong>" + htmlEscape(config_msg) + "</strong></p>";
    config_msg = "";
  }

  if (sta_ssid.length() > 0) {
    html += "<p><strong>Wi-Fi Local: </strong> <em>" + htmlEscape(sta_ssid) + "</em></p>";
  } else {
    html += "<p><strong>Wi-Fi Local: </strong> <em>no definido</em></p>";
  }

  if (WiFi.status() == WL_CONNECTED) {
    html += "<p><strong>Local IP: </strong> <em>" + WiFi.localIP().toString() + "</em></p>";
  } else {
    html += "<p><strong>Local IP: </strong> <em>sin conexión</em></p>";
  }

  if (remote_server_addr.length() > 0 && remote_server_port.length() > 0) {
    html += "<p><strong>Servidor remoto: </strong> <em>" + htmlEscape(remote_server_addr) + ":" + htmlEscape(remote_server_port) + "</em></p>";
  } else {
    html += "<p><strong>Servidor remoto: </strong> <em>no definido</em></p>";
  }

  html += "<form action='/config'><fieldset><legend>Configuración</legend>";
  html += "<p><label for='ssid'>SSID: </label><input type='text' name='ssid' id='ssid' placeholder='Local-WiFi-Name' value='" + htmlEscape(sta_ssid) + "' required></p>";
  html += "<p><label for='pass'>Contraseña del WiFi: </label><input type='password' name='pass' id='pass' placeholder='(vacío = no cambiar)'></p>";
  html += "<p><label for='serverAddr'>Addr Servidor: </label><input type='text' name='serverAddr' id='serverAddr' placeholder='127.0.0.1' value='" + htmlEscape(remote_server_addr) + "' required></p>";
  html += "<p><label for='serverPort'>Port Servidor: </label><input type='text' name='serverPort' id='serverPort' placeholder='8080' value='" + htmlEscape(remote_server_port) + "' required></p>";
  html += "<p><label for='apPass'>Nueva contraseña de esta red (AP): </label><input type='password' name='apPass' id='apPass' placeholder='(vacío = no cambiar)' minlength='8' maxlength='63'></p>";
  html += "<p><input type='submit' value='Actualizar'></p>";
  html += "</fieldset></form>";
  html += "</body></html>";
  return html;
}
