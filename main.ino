#include <Arduino.h>
  #include <Wire.h>
  #include <Adafruit_Sensor.h>
  #include <Adafruit_ADXL345_U.h>
  #include <Adafruit_MPU6050.h>
  #include <WiFi.h>
  #include <PubSubClient.h>

  #define I2C_SDA 21
  #define I2C_SCL 22
  #define BUZZER_PIN 23
  #define BUTTON_PIN 14

  const char* ssid        = "NOMBRE_RED";
  const char* password    = "PASS_WORD";
  const char* mqtt_server = "IP";
  const int   mqtt_port   = 1884;

  const char* DEVICE_ID = "1001";

  char topic_window[64];
  char topic_cmd[64];
  char topic_telemetria[64];
  char topic_cancel[64];

  const int   FS            = 200;
  const int   WINDOW        = 400;
  const long  SAMPLE_US     = 1000000L / FS;
  const float G             = 9.80665f;

  const int   PULSACIONES_REQUERIDAS = 3;
  const unsigned long VENTANA_CANCELACION_MS = 5000;
  const unsigned long DEBOUNCE_MS = 50;

  bool alertaActiva = false;
  int contadorPulsaciones = 0;
  unsigned long primeraPulsacionMs = 0;
  unsigned long ultimoCambioMs = 0;
  int estadoBotonAnterior = HIGH;

  float bufX[WINDOW], bufY[WINDOW], bufZ[WINDOW];
  int   sampleIdx = 0;
  unsigned long lastSampleUs = 0;
  unsigned long lastTelemetryMs = 0;
  const unsigned long TELEMETRY_INTERVAL_MS = 30000;

  Adafruit_ADXL345_Unified adxl = Adafruit_ADXL345_Unified(12345);
  Adafruit_MPU6050 mpu;
  WiFiClient espClient;
  PubSubClient client(espClient);

  void publicarTelemetria();
  void publicarCancelacion();
  void revisarBoton();

  void setup_wifi() {
    delay(10);
    Serial.println("\n--- Escaneando redes visibles para el ESP32 ---");
    int n = WiFi.scanNetworks();
    if (n == 0) {
      Serial.println("NO se ven redes. (¿ESP32 sin antena? ¿todo apagado?)");
    } else {
      for (int i = 0; i < n; i++) {
        Serial.printf("  %d: %s (señal %d dBm) %s\n",
          i + 1, WiFi.SSID(i).c_str(), WiFi.RSSI(i),
          (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) ? "[abierta]" : "[protegida]");
      }
    }
    Serial.println("-----------------------------------------------");

    Serial.print("Conectando a WiFi: ");
    Serial.println(ssid);
    WiFi.begin(ssid, password);

    unsigned long inicio = millis();
    while (WiFi.status() != WL_CONNECTED) {
      delay(500);
      Serial.print(".");
      if (millis() - inicio > 20000) {
        Serial.println("\n!! TIMEOUT: no se pudo conectar en 20s.");
        Serial.printf("   Estado WiFi: %d\n", WiFi.status());
        Serial.println("   Revisa: nombre exacto, contraseña, y que el hotspot esté en 2.4GHz");
        return;
      }
    }
    Serial.println("\nWiFi OK - IP: " + WiFi.localIP().toString());
  }

  void callback(char* topic, byte* payload, unsigned int length) {
    String msg;
    for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
    Serial.printf("Comando recibido [%s]: %s\n", topic, msg.c_str());

    if (msg.indexOf("cancelar_caida") >= 0) {
      Serial.println("Cancelacion confirmada por la edge -> apagar buzzer");
      alertaActiva = false;
      contadorPulsaciones = 0;
      noTone(BUZZER_PIN);
      digitalWrite(BUZZER_PIN, LOW);
      return;
    }

    if (msg.indexOf("caida") >= 0) {
      Serial.println("ALERTA de caida confirmada por la edge -> buzzer");
      alertaActiva = true;
      contadorPulsaciones = 0;
      tone(BUZZER_PIN, 1000, 800);
    }
  }

  void reconnect() {
    while (!client.connected()) {
      Serial.print("Conectando MQTT...");
      String clientId = "FollSensor-" + String(random(0xffff), HEX);
      if (client.connect(clientId.c_str())) {
        Serial.println(" OK");
        client.subscribe(topic_cmd);
        publicarTelemetria();
      } else {
        Serial.printf(" falló rc=%d, reintento en 3s\n", client.state());
        delay(3000);
      }
    }
  }

  void publicarTelemetria() {
    char payload[128];
    snprintf(payload, sizeof(payload),
            "{\"device_id\":%s,\"bateria\":100,\"is_charging\":false}",
            DEVICE_ID);
    bool ok = client.publish(topic_telemetria, payload);
    Serial.printf(ok ? ">> Telemetria enviada: %s\n" : "!! Error al enviar telemetria\n", payload);
  }

  void publicarCancelacion() {
    char payload[192];
    snprintf(payload, sizeof(payload),
            "{\"device_id\":%s,\"is_cancelled_by_user\":true,\"reason\":\"USER_BUTTON_PRESSED\"}",
            DEVICE_ID);
    bool ok = client.publish(topic_cancel, payload);
    Serial.printf(ok ? ">> CANCELACION enviada: %s\n" : "!! Error al enviar cancelacion\n", payload);

    alertaActiva = false;
    contadorPulsaciones = 0;
    noTone(BUZZER_PIN);
    digitalWrite(BUZZER_PIN, LOW);
  }

  void revisarBoton() {
    if (!alertaActiva) {
      return;
    }

    int estadoActual = digitalRead(BUTTON_PIN);
    unsigned long now = millis();

    if (estadoBotonAnterior == HIGH && estadoActual == LOW &&
        (now - ultimoCambioMs) > DEBOUNCE_MS) {
      ultimoCambioMs = now;

      if (contadorPulsaciones == 0 || (now - primeraPulsacionMs) > VENTANA_CANCELACION_MS) {
        contadorPulsaciones = 1;
        primeraPulsacionMs = now;
        Serial.println("[BOTON] Pulsacion 1 (ventana de 5s iniciada)");
      } else {
        contadorPulsaciones++;
        Serial.printf("[BOTON] Pulsacion %d\n", contadorPulsaciones);
      }

      if (contadorPulsaciones >= PULSACIONES_REQUERIDAS) {
        Serial.println("[BOTON] 3 pulsaciones -> CANCELAR FALSA ALARMA");
        publicarCancelacion();
      }
    }

    estadoBotonAnterior = estadoActual;

    if (contadorPulsaciones > 0 && (now - primeraPulsacionMs) > VENTANA_CANCELACION_MS) {
      Serial.println("[BOTON] Ventana de 5s vencida, reiniciando conteo");
      contadorPulsaciones = 0;
    }
  }

  void publicarVentana() {
    const size_t N = WINDOW * sizeof(float);
    static uint8_t packet[WINDOW * 3 * sizeof(float)];
    memcpy(packet,             bufX, N);
    memcpy(packet + N,         bufY, N);
    memcpy(packet + 2 * N,     bufZ, N);

    bool ok = client.publish(topic_window, packet, WINDOW * 3 * sizeof(float));
    Serial.printf(ok ? ">> Ventana enviada (%d bytes)\n" : "!! Error al enviar ventana\n",
                  WINDOW * 3 * (int)sizeof(float));
  }

  void setup() {
    Serial.begin(115200);
    Wire.begin(I2C_SDA, I2C_SCL);
    Wire.setClock(400000);

    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, LOW);
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    if (!adxl.begin()) { Serial.println("No se detecta ADXL345!"); while (1) delay(10); }
    adxl.setRange(ADXL345_RANGE_16_G);
    adxl.setDataRate(ADXL345_DATARATE_200_HZ);
    Serial.println("ADXL345 OK (±16g, 200Hz)");

    if (!mpu.begin()) {
      Serial.println("Aviso: MPU6050 no detectado (no crítico para v1)");
    } else {
      mpu.setAccelerometerRange(MPU6050_RANGE_8_G);
      mpu.setGyroRange(MPU6050_RANGE_500_DEG);
      mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);
      Serial.println("MPU6050 OK (reservado para Fase 2)");
    }

    setup_wifi();

    snprintf(topic_window, sizeof(topic_window),
            "iot/dispositivo_foll/%s/ventana", DEVICE_ID);
    snprintf(topic_cmd, sizeof(topic_cmd),
            "iot/dispositivo_foll/%s/comandos", DEVICE_ID);
    snprintf(topic_telemetria, sizeof(topic_telemetria),
            "iot/dispositivo_foll/%s/telemetria", DEVICE_ID);
    snprintf(topic_cancel, sizeof(topic_cancel),
            "iot/dispositivo_foll/%s/cancelar", DEVICE_ID);
    Serial.printf("Topics MQTT -> ventana: %s | cmd: %s | telemetria: %s | cancelar: %s\n",
                  topic_window, topic_cmd, topic_telemetria, topic_cancel);

    client.setServer(mqtt_server, mqtt_port);
    client.setBufferSize(WINDOW * 3 * sizeof(float) + 64);
    client.setCallback(callback);

    digitalWrite(BUZZER_PIN, HIGH); delay(200); digitalWrite(BUZZER_PIN, LOW);
    Serial.println("=== Muestreo a 200Hz iniciado ===");
    lastSampleUs = micros();
  }

  void loop() {
    if (!client.connected()) reconnect();
    client.loop();

    revisarBoton();

    if (millis() - lastTelemetryMs >= TELEMETRY_INTERVAL_MS) {
      lastTelemetryMs = millis();
      publicarTelemetria();
    }

    unsigned long now = micros();
    if (now - lastSampleUs >= (unsigned long)SAMPLE_US) {
      lastSampleUs += SAMPLE_US;

      sensors_event_t e;
      adxl.getEvent(&e);
      float raw_x = e.acceleration.x / G;
      float raw_y = e.acceleration.y / G;
      float raw_z = e.acceleration.z / G;
      bufX[sampleIdx] =  raw_y;
      bufY[sampleIdx] = -raw_x;
      bufZ[sampleIdx] = -raw_z;
      sampleIdx++;

      if (sampleIdx >= WINDOW) {
        sampleIdx = 0;
        publicarVentana();
      }
    }
  }