#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <driver/i2s.h>
#include <math.h>
#include "secrets.h"


// Public test MQTT broker
const char* mqtt_topic    = "noisemap/decibel";

// Publishing interval: 10000 ms (10 seconds)
const unsigned long publishInterval = 10000;
unsigned long lastPublishTime = 0;

// WiFi and MQTT Client Setup
WiFiClient espClient;
PubSubClient client(espClient);


// ==========================================
// INMP441 I2S & AUDIO CONFIGURATION
// ==========================================
#define I2S_WS   25
#define I2S_SCK  26
#define I2S_SD   33
#define I2S_PORT I2S_NUM_0

#define SAMPLE_RATE           48000
#define CHUNK_SAMPLES         1000   // ~20.8 ms per I2S read
#define CHUNKS_PER_FAST       6      // 6 * 1000 = 6000 samples (125 ms "Fast" window)
#define CALIBRATION_OFFSET_DB 113  // Adjust after comparing against iPhone using decibelX app
#define FULL_SCALE_24BIT      8388608.0

int32_t rawBuffer[CHUNK_SAMPLES];

// Accumulators across the publishInterval
double   intervalSumSq   = 0.0;
uint32_t intervalSamples = 0;
double   intervalLmaxDb  = -INFINITY;

// ==========================================
// A-WEIGHTING BIQUAD FILTER (IEC 61672-1 @ 48 kHz)
// ToDo: Need to study this and understand how it works. 
// For now, just using it as a black box to apply A-weighting to the audio samples.
// ==========================================
struct Biquad {
  double b0, b1, b2, a1, a2;
  double z1 = 0.0, z2 = 0.0;

  inline double process(double in) {
    double out = b0 * in + z1;
    z1 = b1 * in - a1 * out + z2;
    z2 = b2 * in - a2 * out;
    return out;
  }
};

Biquad aWeight1 = {  0.997309, -1.994618,  0.997309, -1.994614,  0.994622 };
Biquad aWeight2 = {  0.947260, -1.894520,  0.947260, -1.893802,  0.895092 };
Biquad aWeight3 = {  0.322770,  0.645540,  0.322770,  0.025394,  0.000161 };

inline double applyAWeighting(double sample) {
  double y = aWeight1.process(sample);
  y = aWeight2.process(y);
  return aWeight3.process(y);
}

// ==========================================
// HARDWARE & NETWORK SETUP
// ==========================================
void setupI2S() {
  const i2s_config_t i2s_config = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 4,
    .dma_buf_len = 500,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0
  };

  const i2s_pin_config_t pin_config = {
    .bck_io_num = I2S_SCK,
    .ws_io_num = I2S_WS,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_SD
  };

  i2s_driver_install(I2S_PORT, &i2s_config, 0, NULL);
  i2s_set_pin(I2S_PORT, &pin_config);
  i2s_zero_dma_buffer(I2S_PORT);
}

void setupWiFi() {
  delay(10);
  Serial.println();
  Serial.print("Connecting to WiFi: ");
  Serial.println(WIFI_SSID);

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.println("\nWiFi connected!");
  Serial.print("IP Address: ");
  Serial.println(WiFi.localIP());
}

void reconnectMQTT() {
  while (!client.connected()) {
    Serial.print("Attempting MQTT connection to ");
    Serial.print(MQTT_SERVER);
    Serial.print("...");

    bool connected = false;
    if (strlen(MQTT_USER) > 0) {
      connected = client.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASSWORD);
    } else {
      connected = client.connect(MQTT_CLIENT_ID);
    }

    if (connected) {
      Serial.println(" CONNECTED!");
      i2s_zero_dma_buffer(I2S_PORT); // Clear stale audio buffered during reconnect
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
  delay(500);

  setupWiFi();
  // Setup MQTT client
  client.setServer(MQTT_SERVER, MQTT_PORT);
  setupI2S();

  lastPublishTime = millis();
}

void loop() {
  // 1. Maintain WiFi & MQTT connections
  if (WiFi.status() != WL_CONNECTED) {
    setupWiFi();
  }
  if (!client.connected()) {
    reconnectMQTT();
  }
  client.loop();

  // 2. Capture and A-weight one 125 ms "Fast" audio block
  double fastSumSq = 0.0;
  uint32_t fastSamples = 0;

  for (int c = 0; c < CHUNKS_PER_FAST; c++) {
    size_t bytesRead = 0;
    i2s_read(I2S_PORT, rawBuffer, sizeof(rawBuffer), &bytesRead, portMAX_DELAY);
    int count = bytesRead / sizeof(int32_t);

    for (int i = 0; i < count; i++) {
      double norm = (double)(rawBuffer[i] >> 8) / FULL_SCALE_24BIT;
      double weighted = applyAWeighting(norm);
      fastSumSq += weighted * weighted;
    }
    fastSamples += count;
  }

  if (fastSamples > 0) {
    double fastRms = sqrt(fastSumSq / fastSamples);
    double fastDb = (fastRms > 1e-9)
        ? (20.0 * log10(fastRms) + CALIBRATION_OFFSET_DB)
        : 0.0;

    if (fastDb > intervalLmaxDb) {
      intervalLmaxDb = fastDb;
    }

    intervalSumSq += fastSumSq;
    intervalSamples += fastSamples;
  }

  // 3. Publish LAeq & Lmax every publishInterval ms
  unsigned long currentMillis = millis();
  if (currentMillis - lastPublishTime >= publishInterval) {
    lastPublishTime = currentMillis;

    if (intervalSamples > 0) {
      double intervalRms = sqrt(intervalSumSq / intervalSamples);
      double laeqDb = (intervalRms > 1e-9)
          ? (20.0 * log10(intervalRms) + CALIBRATION_OFFSET_DB)
          : 0.0;

      char payload[128];
      snprintf(payload, sizeof(payload),
               "{\"laeq\": %.1f, \"max_125ms\": %.1f, \"uptime_sec\": %lu}",
               laeqDb, intervalLmaxDb, currentMillis / 1000);

      Serial.print("Publishing to [");
      Serial.print(mqtt_topic);
      Serial.print("]: ");
      Serial.println(payload);

      if (client.publish(mqtt_topic, payload)) {
        Serial.println("Publish SUCCESS");
      } else {
        Serial.println("Publish FAILED");
      }
    }

    // Reset accumulators for the next interval
    intervalSumSq   = 0.0;
    intervalSamples = 0;
    intervalLmaxDb  = -INFINITY;
  }
}