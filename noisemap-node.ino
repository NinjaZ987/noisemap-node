#include <WiFi.h>
#include <PubSubClient.h>


#ifndef STASSID
#define STASSID "--"
#define STAPSK "--"
#endif


// ==========================================
// CONFIGURATION: Update with your network & broker details
// ==========================================
const char* ssid = STASSID;
const char* password = STAPSK;

// Public test MQTT broker (or use your own local broker like Mosquitto, HiveMQ, Adafruit IO, etc.)
const char* mqtt_server   = "broker.hivemq.com"; 
const int mqtt_port       = 1883;
const char* mqtt_user     = "";         // Leave blank if no authentication required
const char* mqtt_pass     = "";         // Leave blank if no authentication required
const char* mqtt_topic    = "esp32/sound/decibel";
const char* mqtt_client_id = "ESP32_Sound_Sensor_Sim";

// Publishing interval: 2000 ms (2 seconds)
const unsigned long publishInterval = 2000;
unsigned long lastPublishTime = 0;

// WiFi and MQTT Client Setup
WiFiClient espClient;
PubSubClient client(espClient);

// ==========================================
// DUMMY DECIBEL GENERATOR STATE
// ==========================================
float baseDb = 52.0; // Starting baseline dB (quiet office/room)

// Generates natural-sounding decibel fluctuations
float generateDummyDecibel() {
  // Random small walk (-2.5 to +2.5 dB)
  float fluctuation = ((float)random(-250, 250)) / 100.0;
  baseDb += fluctuation;

  // Keep baseline roughly within natural indoor ranges (40 dB to 65 dB)
  if (baseDb < 38.0) baseDb = 38.0;
  if (baseDb > 68.0) baseDb = 68.0;

  // 8% chance of a random spike (door slam, conversation, clapping, traffic)
  float finalDb = baseDb;
  if (random(0, 100) < 8) {
    float spike = ((float)random(1500, 3000)) / 100.0; // +15 to +30 dB spike
    finalDb += spike;
    Serial.print("[SPIKE DETECTED!] ");
  }

  // Ensure output stays in realistic human hearing bounds (35 to 98 dB)
  if (finalDb > 98.0) finalDb = 98.0;
  if (finalDb < 35.0) finalDb = 35.0;

  return finalDb;
}

// ==========================================
// WIFI & MQTT CONNECTION MANAGERS
// ==========================================
void setupWiFi() {
  delay(10);
  Serial.println();
  Serial.print("Connecting to WiFi: ");
  Serial.println(ssid);

  WiFi.begin(ssid, password);

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.println("\nWiFi connected!");
  Serial.print("IP Address: ");
  Serial.println(WiFi.localIP());
}

void reconnectMQTT() {
  // Loop until we're reconnected (or non-blocking if needed)
  while (!client.connected()) {
    Serial.print("Attempting MQTT connection to ");
    Serial.print(mqtt_server);
    Serial.print("...");

    // Attempt to connect
    bool connected = false;
    if (strlen(mqtt_user) > 0) {
      connected = client.connect(mqtt_client_id, mqtt_user, mqtt_pass);
    } else {
      connected = client.connect(mqtt_client_id);
    }

    if (connected) {
      Serial.println(" CONNECTED!");
    } else {
      Serial.print(" FAILED, rc=");
      Serial.print(client.state());
      Serial.println(" -> Retrying in 5 seconds...");
      delay(5000);
    }
  }
}

// ==========================================
// ARDUINO CORE FUNCTIONS
// ==========================================
void setup() {
  Serial.begin(115200);
  
  // Seed random number generator with analog noise
  randomSeed(analogRead(0));

  setupWiFi();
  client.setServer(mqtt_server, mqtt_port);
}

void loop() {
  // Ensure WiFi and MQTT stay connected
  if (WiFi.status() != WL_CONNECTED) {
    setupWiFi();
  }
  if (!client.connected()) {
    reconnectMQTT();
  }
  
  // Keep the MQTT client loop running (handles keep-alives)
  client.loop();

  unsigned long currentMillis = millis();

  // Non-blocking timer for transmission
  if (currentMillis - lastPublishTime >= publishInterval) {
    lastPublishTime = currentMillis;

    // Generate simulated decibel reading
    float decibel = generateDummyDecibel();

    // Create JSON payload string
    char payload[128];
    snprintf(payload, sizeof(payload), 
             "{\"decibels\": %.1f, \"uptime_sec\": %lu}", 
             decibel, currentMillis / 1000);

    Serial.print("Publishing to [");
    Serial.print(mqtt_topic);
    Serial.print("]: ");
    Serial.println(payload);

    // Publish to MQTT broker
    if (client.publish(mqtt_topic, payload)) {
      Serial.println("Publish SUCCESS");
    } else {
      Serial.println("Publish FAILED");
    }
  }
}