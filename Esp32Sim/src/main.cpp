/*
 * ============================================================
 *  SONDA DI LIVELLO IDRICO - FIRMWARE ESP32
 * ============================================================
 *
 *  Hardware : LILYGO T-SIM7600G-H (ESP32 + modem LTE SIM7600)
 *  Sensori  : AJ-SR04M (ultrasuoni)  +  ToF (VL53L0X o VL53L5CX)
 *  Posizione: GPS integrato nel SIM7600 (comandi AT+CGPS)
 *  Rete     : LTE (SIM7600) oppure WiFi -> MQTT
 *  Consumi  : deep-sleep tra una misura e l'altra (disattivabile)
 *
 *  Librerie (vedi platformio.ini):
 *    - TinyGSM            (Volodymyr Shymanskyy)
 *    - PubSubClient       (Nick O'Leary)
 *    - Adafruit_VL53L0X   (solo se TOF_DRIVER = VL53L0X)
 *    - SparkFun VL53L5CX  (solo se TOF_DRIVER = VL53L5CX)
 *
 * ------------------------------------------------------------
 *  PAYLOAD MQTT (compatibile con la dashboard di argine/)
 * ------------------------------------------------------------
 *
 *  Topic: 421342415/Rio_Molini_0
 *
 *  {
 *    "client-id":     "id_Rio_Molini_0",
 *    "label":         "Rio Molini 0",
 *    "lat":           45.890000,
 *    "lon":           11.040000,
 *    "ultrasonic_cm": 123.45,
 *    "tof_cm":        122.80,
 *    "rssi":          18,
 *    "net":           "LTE"
 *  }
 *
 *  Note di compatibilita':
 *    - il nome mostrato sul web e' "label"; l'id del dispositivo viene
 *      ricavato dal topic (argine/internal/telemetry.ParseTopic);
 *    - "ultrasonic_cm" e "tof_cm" sono le due misure di livello accettate
 *      dal parser; "water_level_cm" e' di norma calcolato da Argine a
 *      partire dagli ultrasuoni e il firmware lo invia solo come
 *      ripiego quando gli ultrasuoni non danno una misura valida;
 *    - i campi non validi vengono OMESSI, non inviati a -1: cosi' la
 *      dashboard non disegna valori finti;
 *    - "timestamp" e' facoltativo e viene aggiunto da Argine alla ricezione,
 *      quindi il dispositivo non deve sincronizzare un orologio.
 *
 *  Con FEATURE_WIFI 1 il campo "net" vale "WiFi" e "rssi" e' la potenza
 *  in dBm (valore negativo, es. -55): la dashboard lo mostra cosi' com'e'.
 *
 * ============================================================
 *  FEATURE FLAGS
 * ============================================================
 *
 *  Ogni flag e' un interruttore di compilazione: 0 = codice e libreria
 *  esclusi dal firmware. I valori si possono forzare anche da
 *  platformio.ini con  build_flags = -D NOME=1  (le #ifndef qui sotto
 *  rispettano il valore passato dal build system).
 *
 *  Flag disponibili (i valori si impostano nella sezione qui sotto):
 *
 *    DEBUG_MODE         log su Serial
 *    FEATURE_ULTRASONIC sensore AJ-SR04M
 *    FEATURE_TOF        sensore ToF laser (0 = nessun codice ToF)
 *    TOF_DRIVER         driver ToF: 0 = VL53L0X, 1 = VL53L5CX
 *    TOF_LONG_RANGE     VL53L0X in modalita' long range (~2 m)
 *    FEATURE_GPS        GPS interno del SIM7600
 *    FEATURE_CELLULAR   modem LTE e connessione dati
 *    FEATURE_WIFI       usa il WiFi al posto del LTE (solo per test)
 *    FEATURE_TEST_DATA  invia la sequenza di dati di prova (vedi sotto)
 *    FEATURE_MQTT       pubblicazione MQTT (richiede LTE o WiFi)
 *    FEATURE_DEEP_SLEEP deep-sleep tra i cicli (forzato da TEST_MODE)
 *    TEST_MODE          tempi ridotti e niente deep-sleep (solo test)
 *
 *  Per pubblicare in WiFi servono FEATURE_WIFI 1 e FEATURE_MQTT 1 con
 *  SSID/password impostati piu' sotto.
 *
 *  DATI DI TEST
 *  Con FEATURE_TEST_DATA 1 i sensori non vengono letti: a ogni ciclo (o a
 *  ogni risveglio dal deep-sleep) viene inviato il campione successivo
 *  della tabella TEST_SAMPLES. Serve a provare dashboard e MQTT senza
 *  hardware. NON e' un ripiego: con FEATURE_TEST_DATA 0, se il sensore
 *  non da' una misura valida il ciclo viene saltato e non viene inviato
 *  nulla. Un sensore guasto e' un problema diverso e non va mascherato
 *  con valori finti.
 *
 *  FEATURE_WIFI ha la precedenza: quando vale 1 il modem LTE e il GPS
 *  vengono esclusi automaticamente (il GPS e' dentro il SIM7600). In
 *  quel caso la posizione resta quella di ripiego salvata in RTC.
 *
 *  Esempi:
 *    - ToF non ancora collegato  -> FEATURE_TOF 0
 *    - sensore ToF a 8x8         -> TOF_DRIVER 1 (VL53L5CX)
 *    - prove a casa in WiFi      -> FEATURE_WIFI 1 + WiFi SSID/password
 *    - prove in laboratorio      -> TEST_MODE 1
 *
 *  Con TEST_MODE 1 il deep-sleep viene disattivato e il ciclo viene
 *  ripetuto ogni CYCLE_DELAY_MS: la seriale resta collegata e si vedono
 *  subito i tentativi di misura, rete e MQTT.
 * ============================================================
 */

#include <Arduino.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// ------------------------------------------------------------
//  Valori di default dei feature flag
// ------------------------------------------------------------

#ifndef DEBUG_MODE
#define DEBUG_MODE 1
#endif

#ifndef FEATURE_ULTRASONIC
#define FEATURE_ULTRASONIC 1
#endif

#ifndef FEATURE_TOF
#define FEATURE_TOF 0
#endif

#define TOF_DRIVER_VL53L0X 0   // single point, fino a ~2 m (long range)
#define TOF_DRIVER_VL53L5CX 1  // matrice 8x8, fino a ~4 m
#ifndef TOF_DRIVER
#define TOF_DRIVER TOF_DRIVER_VL53L0X
#endif

#ifndef TOF_LONG_RANGE
#define TOF_LONG_RANGE 0
#endif

#ifndef FEATURE_GPS
#define FEATURE_GPS 1
#endif

#ifndef FEATURE_CELLULAR
#define FEATURE_CELLULAR 0
#endif

#ifndef FEATURE_WIFI
#define FEATURE_WIFI 1
#endif

#ifndef FEATURE_TEST_DATA
#define FEATURE_TEST_DATA 0
#endif

#ifndef FEATURE_MQTT
#define FEATURE_MQTT 1
#endif

#ifndef FEATURE_DEEP_SLEEP
#define FEATURE_DEEP_SLEEP 0
#endif

#ifndef TEST_MODE
#define TEST_MODE 1
#endif

// ------------------------------------------------------------
//  Coerenza tra i flag: gli errori si vedono in compilazione
// ------------------------------------------------------------

// Il WiFi sostituisce il LTE: il GPS interno del SIM7600 non e' quindi
// disponibile e resta la posizione di ripiego salvata in RTC.
#if FEATURE_WIFI
#undef FEATURE_CELLULAR
#define FEATURE_CELLULAR 0
#undef FEATURE_GPS
#define FEATURE_GPS 0
#endif

#if FEATURE_MQTT && !FEATURE_CELLULAR && !FEATURE_WIFI
#error "FEATURE_MQTT richiede FEATURE_CELLULAR oppure FEATURE_WIFI"
#endif

#if FEATURE_WIFI && !FEATURE_MQTT
#warning "FEATURE_WIFI senza FEATURE_MQTT: il JSON resta solo sulla seriale"
#endif

#if FEATURE_GPS && !FEATURE_CELLULAR
#error "FEATURE_GPS richiede FEATURE_CELLULAR (il GPS e' dentro il SIM7600)"
#endif

#if FEATURE_TOF && TOF_DRIVER != TOF_DRIVER_VL53L0X && TOF_DRIVER != TOF_DRIVER_VL53L5CX
#error "TOF_DRIVER deve essere TOF_DRIVER_VL53L0X oppure TOF_DRIVER_VL53L5CX"
#endif

// I dati di prova devono comunque produrre almeno una misura di livello:
// senza sensori attivi il payload non avrebbe nessun campo utile.
#if FEATURE_TEST_DATA && !FEATURE_ULTRASONIC && !FEATURE_TOF
#error "FEATURE_TEST_DATA richiede FEATURE_ULTRASONIC oppure FEATURE_TOF"
#endif

// In TEST_MODE il ciclo e' continuo, cosi' la seriale resta disponibile.
#if TEST_MODE
#undef FEATURE_DEEP_SLEEP
#define FEATURE_DEEP_SLEEP 0
#endif

// ------------------------------------------------------------
//  Include opzionali (dipendono dai flag)
// ------------------------------------------------------------

#if FEATURE_WIFI
#include <WiFi.h>
#endif

#if FEATURE_CELLULAR
#include <TinyGsmClient.h>
#endif

#if FEATURE_MQTT
#include <PubSubClient.h>
#endif

#if FEATURE_TOF
#include <Wire.h>
#if TOF_DRIVER == TOF_DRIVER_VL53L0X
#include <Adafruit_VL53L0X.h>
#define TOF_NAME "VL53L0X"
#elif TOF_DRIVER == TOF_DRIVER_VL53L5CX
#include <SparkFun_VL53L5CX_Library.h>
#define TOF_NAME "VL53L5CX"
#endif
#endif

#if FEATURE_DEEP_SLEEP
#include <esp_sleep.h>
#endif

// ============================================================
//  LOG
// ============================================================

#define DEBUG_SERIAL Serial

#if DEBUG_MODE
#define DEBUG_PRINT(x) DEBUG_SERIAL.print(x)
#define DEBUG_PRINTLN(x) DEBUG_SERIAL.println(x)
#define DEBUG_PRINTF(...) DEBUG_SERIAL.printf(__VA_ARGS__)
#else
#define DEBUG_PRINT(x)
#define DEBUG_PRINTLN(x)
#define DEBUG_PRINTF(...)
#endif

// ============================================================
//  CONFIGURAZIONE UTENTE
// ============================================================

// --- Rete mobile -------------------------------------------------
static const char* APN = "web";
static const char* APN_USER = "";
static const char* APN_PASS = "";
static const char* SIM_PIN = "1024";  // "" se la SIM non ha PIN

// --- WiFi (solo con FEATURE_WIFI 1) ------------------------------
// Inserire qui le credenziali della rete di prova: il firmware usa il
// WiFi al posto del LTE mantenendo lo stesso broker e lo stesso topic.
static const char* WIFI_SSID = "myspot";
static const char* WIFI_PASS = "settete7";

// --- MQTT --------------------------------------------------------
// Topic e label devono corrispondere all'anagrafica della dashboard:
// l'id dispositivo (ultimo segmento del topic) e' "Rio_Molini_0".
static const char* MQTT_SERVER = "broker.hivemq.com";
static const uint16_t MQTT_PORT = 1883;
static const char* MQTT_TOPIC = "421342415/Rio_Molini_0";
static const char* CLIENT_ID = "id_Rio_Molini_0";
static const char* LABEL = "Rio Molini 0";

// --- Posizione di ripiego ---------------------------------------
// Usata finche' il GPS non ha mai prodotto un fix valido.
static const float DEFAULT_LAT = 45.890f;
static const float DEFAULT_LON = 11.040f;

// ============================================================
//  TEMPI (normalmente / TEST_MODE)
// ============================================================

#if TEST_MODE
// Ciclo continuo con attese corte: serve a verificare in fretta che
// sensori, rete e MQTT funzionino.
static constexpr uint32_t SLEEP_SEC = 15;
static constexpr uint32_t CYCLE_DELAY_MS = 5000;
static constexpr uint32_t NETWORK_TIMEOUT_MS = 30000;
static constexpr int MQTT_RETRY_COUNT = 2;
static constexpr uint32_t MQTT_RETRY_DELAY_MS = 1000;
static constexpr uint32_t GPS_FIX_TIMEOUT_MS = 20000;
static constexpr uint32_t GPS_POLL_INTERVAL_MS = 1000;
static constexpr uint32_t GPS_EVERY_N = 1;      // un tentativo per ciclo
static constexpr uint32_t GPS_RETRY_CYCLES = 1; // riprova quasi subito
static constexpr uint32_t TOF_READY_TIMEOUT_MS = 1000;
static constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 10000;
#else
// Produzione: una misura ogni 5 minuti, GPS una volta al giorno.
static constexpr uint32_t SLEEP_SEC = 300;
static constexpr uint32_t CYCLE_DELAY_MS = 300;  // usato solo senza deep-sleep
static constexpr uint32_t NETWORK_TIMEOUT_MS = 90000;
static constexpr int MQTT_RETRY_COUNT = 4;
static constexpr uint32_t MQTT_RETRY_DELAY_MS = 3000;
static constexpr uint32_t GPS_FIX_TIMEOUT_MS = 120000;
static constexpr uint32_t GPS_POLL_INTERVAL_MS = 1500;
static constexpr uint32_t GPS_EVERY_N = 288;     // 288 x 5 min = 24 h
static constexpr uint32_t GPS_RETRY_CYCLES = 12; // dopo un fix mancato: ~1 h
static constexpr uint32_t TOF_READY_TIMEOUT_MS = 2000;
static constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000;
#endif

// ============================================================
//  PIN
// ============================================================

// Modem SIM7600 (collegamenti fissi sulla scheda)
#define MODEM_TX 27
#define MODEM_RX 26
#define MODEM_PWRKEY 4
#define MODEM_DTR 32

// Sensore a ultrasuoni AJ-SR04M.
// GPIO5 sulla board e' anche il RST del modem, ma il firmware non pilota
// quel pin (TinyGSM fa il reset via AT): resta quindi libero per il trigger,
// come verificato sul banco di prova.
#define US_TRIG 5
#define US_ECHO 18

// Bus I2C del ToF
#define I2C_SDA 21
#define I2C_SCL 22

// ============================================================
//  LIMITI E COSTANTI DEI SENSORI
// ============================================================

static constexpr float INVALID_DISTANCE = -1.0f;

// AJ-SR04M: portata dichiarata 2 cm - 450 cm.
static constexpr float ULTRASONIC_MIN_CM = 2.0f;
static constexpr float ULTRASONIC_MAX_CM = 450.0f;
static constexpr uint32_t ULTRASONIC_TIMEOUT_US = 30000; // ~5 m andata/ritorno

// ToF: scarto le misure fuori portata o troppo vicine (rumore sul vetrino).
static constexpr float TOF_MIN_CM = 2.0f;
static constexpr float TOF_MAX_CM = 400.0f;

// Buffer del payload: il JSON completo e' ~250 caratteri.
static constexpr size_t PAYLOAD_BUFFER_SIZE = 400;
static constexpr size_t MQTT_BUFFER_SIZE = 512;

// ============================================================
//  MEMORIA RTC (sopravvive al deep-sleep)
// ============================================================

RTC_DATA_ATTR uint32_t boot_count = 0;
RTC_DATA_ATTR float stored_lat = DEFAULT_LAT;
RTC_DATA_ATTR float stored_lon = DEFAULT_LON;
#if FEATURE_GPS
// Parte da GPS_EVERY_N: al primo ciclo con rete si tenta subito un fix.
RTC_DATA_ATTR uint32_t cycles_since_gps = GPS_EVERY_N;
#endif

// ============================================================
//  OGGETTI GLOBALI
// ============================================================

#if FEATURE_WIFI
// Il client di rete ha lo stesso tipo di interfaccia (Client) sia per
// WiFi sia per il modem: PubSubClient non cambia.
WiFiClient net_client;
#elif FEATURE_CELLULAR
HardwareSerial SerialSIM(1);
TinyGsm modem(SerialSIM);
TinyGsmClient net_client(modem);
#endif

#if FEATURE_MQTT
PubSubClient mqtt_client(net_client);
#endif

#if FEATURE_TOF && !FEATURE_TEST_DATA
static bool tof_ready = false;
#endif

// ============================================================
//  UTILITA' COMUNI
// ============================================================

static inline bool distance_valid(float cm) {
  return cm >= 0.0f;
}

// ============================================================
//  DATI DI TEST
// ============================================================
//
// Sequenza inviata solo con FEATURE_TEST_DATA 1: simula un livello
// dell'acqua che oscilla tra ~118 e ~126 cm. Viene percorso un campione
// per ciclo (o per risveglio dal deep-sleep) e poi si ricomincia.
// I sensori reali non vengono letti in questa modalita'.

#if FEATURE_TEST_DATA
struct TestSample {
  float ultrasonic_cm;
  float tof_cm;
};

static const TestSample TEST_SAMPLES[] = {
    {118.20f, 117.80f},
    {119.10f, 118.70f},
    {120.40f, 119.90f},
    {121.30f, 120.80f},
    {122.60f, 122.10f},
    {123.80f, 123.20f},
    {125.10f, 124.60f},
    {126.00f, 125.40f},
    {124.70f, 124.10f},
    {123.00f, 122.50f},
    {121.40f, 120.90f},
    {119.80f, 119.30f},
};

static const size_t TEST_SAMPLE_COUNT =
    sizeof(TEST_SAMPLES) / sizeof(TEST_SAMPLES[0]);

// L'indice sta in RTC: con il deep-sleep attivo la sequenza prosegue
// anche dopo il riavvio.
RTC_DATA_ATTR uint32_t test_sample_index = 0;

static const TestSample& next_test_sample() {
  const size_t index = test_sample_index % TEST_SAMPLE_COUNT;
  test_sample_index = (test_sample_index + 1) % TEST_SAMPLE_COUNT;

  const TestSample& sample = TEST_SAMPLES[index];
  DEBUG_PRINTF("[TEST] Campione %u/%u: US=%.2f cm | ToF=%.2f cm\n",
               static_cast<unsigned>(index + 1),
               static_cast<unsigned>(TEST_SAMPLE_COUNT), sample.ultrasonic_cm,
               sample.tof_cm);
  return sample;
}
#endif

// ============================================================
//  SENSORE A ULTRASUONI AJ-SR04M
// ============================================================

#if FEATURE_ULTRASONIC && !FEATURE_TEST_DATA
/*
 * Misura la distanza dall'ostacolo piu' vicino.
 * Ritorna INVALID_DISTANCE se l'eco non arriva entro il timeout.
 */
static float measure_ultrasonic() {
  digitalWrite(US_TRIG, LOW);
  delayMicroseconds(2);
  digitalWrite(US_TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(US_TRIG, LOW);

  const unsigned long duration_us = pulseIn(US_ECHO, HIGH, ULTRASONIC_TIMEOUT_US);
  if (duration_us == 0) return INVALID_DISTANCE;

  // Velocita' del suono 343 m/s = 0.0343 cm/us; l'eco fa andata e ritorno.
  const float cm = duration_us * 0.0343f / 2.0f;
  if (cm < ULTRASONIC_MIN_CM || cm > ULTRASONIC_MAX_CM) return INVALID_DISTANCE;
  return cm;
}
#endif

// ============================================================
//  SENSORE ToF
// ============================================================

#if FEATURE_TOF && !FEATURE_TEST_DATA && TOF_DRIVER == TOF_DRIVER_VL53L0X
// --- VL53L0X: misura singola, I2C 0x29 -------------------------

static Adafruit_VL53L0X lox;

static bool tof_begin() {
  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setClock(400000);

  const Adafruit_VL53L0X::VL53L0X_Sense_config_t config =
      TOF_LONG_RANGE ? Adafruit_VL53L0X::VL53L0X_SENSE_LONG_RANGE
                     : Adafruit_VL53L0X::VL53L0X_SENSE_DEFAULT;
  if (!lox.begin(VL53L0X_I2C_ADDR, false, &Wire, config)) return false;

  // 50 ms di integrazione: buon compromesso tra rumore e tempo di misura.
  lox.setMeasurementTimingBudgetMicroSeconds(50000);
  return true;
}

static float tof_measure_cm() {
  VL53L0X_RangingMeasurementData_t measurement;
  lox.rangingTest(&measurement, false);

  // RangeStatus 0 = misura valida; gli altri valori indicano segnale
  // debole, target fuori portata o errore interno.
  if (measurement.RangeStatus != 0) return INVALID_DISTANCE;

  const float cm = measurement.RangeMilliMeter / 10.0f;
  if (cm < TOF_MIN_CM || cm > TOF_MAX_CM) return INVALID_DISTANCE;
  return cm;
}

#elif FEATURE_TOF && !FEATURE_TEST_DATA && TOF_DRIVER == TOF_DRIVER_VL53L5CX
// --- VL53L5CX: matrice 8x8, media delle zone valide ------------

static SparkFun_VL53L5CX vl53;
static VL53L5CX_ResultsData vl53_data;

static bool tof_begin() {
  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setClock(400000);

  if (!vl53.begin()) return false;
  if (!vl53.setResolution(64)) return false;  // 8x8
  vl53.setRangingFrequency(15);               // 15 Hz

  // Il ranging resta attivo tra un ciclo e l'altro: in TEST_MODE setup()
  // viene eseguito una sola volta, quindi non va fermato dopo la misura.
  return vl53.startRanging();
}

static float tof_measure_cm() {
  const uint32_t start = millis();
  while (!vl53.isDataReady() && millis() - start < TOF_READY_TIMEOUT_MS) {
    delay(20);
  }
  if (!vl53.isDataReady()) return INVALID_DISTANCE;
  if (!vl53.getRangingData(&vl53_data)) return INVALID_DISTANCE;

  // Media delle sole zone con una distanza plausibile: le zone che
  // puntano fuori dal corso d'acqua restituiscono valori assurdi o 0.
  float sum = 0.0f;
  uint16_t count = 0;
  for (uint16_t i = 0; i < 64; i++) {
    const int16_t mm = vl53_data.distance_mm[i];
    if (mm <= 0) continue;
    const float cm = mm / 10.0f;
    if (cm < TOF_MIN_CM || cm > TOF_MAX_CM) continue;
    sum += cm;
    count++;
  }
  return (count > 0) ? (sum / count) : INVALID_DISTANCE;
}
#endif

// ============================================================
//  GPS INTERNO DEL SIM7600 (comandi AT+CGPS)
// ============================================================

#if FEATURE_GPS
/*
 * Legge quanto disponibile sulla seriale del modem entro timeout_ms.
 * Ritorna false se non arriva nulla.
 */
static bool read_sim_response(char* out, size_t out_size, uint32_t timeout_ms) {
  size_t idx = 0;
  const uint32_t start = millis();

  while (millis() - start < timeout_ms && idx < out_size - 1) {
    while (SerialSIM.available() && idx < out_size - 1) {
      out[idx++] = static_cast<char>(SerialSIM.read());
    }
    delay(5);
  }

  out[idx] = '\0';
  return idx > 0;
}

static void drain_sim_serial() {
  while (SerialSIM.available()) SerialSIM.read();
}

/*
 * Converte il formato NMEA "gradi/minuti" (es. 4534.5678) in gradi
 * decimali (45.576130).
 */
static float nmea_to_decimal(float value) {
  const int degrees = static_cast<int>(value / 100.0f);
  const float minutes = fmodf(value, 100.0f);
  return degrees + minutes / 60.0f;
}

/*
 * Abilita il GNSS del SIM7600, attende un fix e lo disabilita.
 * Ritorna true solo se lat/lon contengono una posizione valida.
 */
static bool read_gps_fix(float& lat_out, float& lon_out, uint32_t timeout_ms) {
  DEBUG_PRINTLN(F("[GPS] Abilitazione GNSS interno (AT+CGPS=1)"));
  drain_sim_serial();
  SerialSIM.println(F("AT+CGPS=1"));
  delay(1500);

  char response[192];
  char info[128];
  const uint32_t start = millis();
  bool announced = false;

  while (millis() - start < timeout_ms) {
    SerialSIM.println(F("AT+CGPSINFO"));

    if (!read_sim_response(response, sizeof(response), 800)) {
      delay(GPS_POLL_INTERVAL_MS);
      continue;
    }

    char* payload = strstr(response, "+CGPSINFO:");
    if (payload == nullptr) {
      if (!announced) {
        DEBUG_PRINTLN(F("[GPS] In attesa del fix..."));
        announced = true;
      }
      delay(GPS_POLL_INTERVAL_MS);
      continue;
    }

    payload += strlen("+CGPSINFO:");
    while (*payload == ' ' || *payload == ':') payload++;

    strncpy(info, payload, sizeof(info) - 1);
    info[sizeof(info) - 1] = '\0';

    // Nessun fix: la risposta ha i campi vuoti (",,,,,,,").
    if (strstr(info, ",,,,,,,") != nullptr) {
      if (!announced) {
        DEBUG_PRINTLN(F("[GPS] In attesa del fix..."));
        announced = true;
      }
      delay(GPS_POLL_INTERVAL_MS);
      continue;
    }

    float lat_raw, lon_raw;
    char ns, ew;
    if (sscanf(info, "%f,%c,%f,%c", &lat_raw, &ns, &lon_raw, &ew) != 4) {
      DEBUG_PRINTLN(F("[GPS] Risposta non interpretabile"));
      delay(GPS_POLL_INTERVAL_MS);
      continue;
    }

    lat_out = nmea_to_decimal(lat_raw);
    lon_out = nmea_to_decimal(lon_raw);
    if (ns == 'S') lat_out = -lat_out;
    if (ew == 'W') lon_out = -lon_out;

    if (fabsf(lat_out) > 90.0f || fabsf(lon_out) > 180.0f) {
      DEBUG_PRINTLN(F("[GPS] Coordinate fuori range"));
      delay(GPS_POLL_INTERVAL_MS);
      continue;
    }

    DEBUG_PRINTF("[GPS] Fix acquisito: lat=%.6f lon=%.6f\n", lat_out, lon_out);
    SerialSIM.println(F("AT+CGPS=0"));
    return true;
  }

  DEBUG_PRINTLN(F("[GPS] Timeout: nessun fix"));
  SerialSIM.println(F("AT+CGPS=0"));
  return false;
}
#endif

// ============================================================
//  MODEM SIM7600G-H
// ============================================================

#if FEATURE_CELLULAR
/*
 * Sequenza di accensione del SIM7600: impulso di ~1 s su PWRKEY e DTR
 * tenuto basso. Il modem resta acceso finche' non lo si spegne.
 */
static void modem_power_on() {
  pinMode(MODEM_PWRKEY, OUTPUT);
  digitalWrite(MODEM_PWRKEY, LOW);
  delay(100);
  digitalWrite(MODEM_PWRKEY, HIGH);
  delay(1000);
  digitalWrite(MODEM_PWRKEY, LOW);

  pinMode(MODEM_DTR, OUTPUT);
  digitalWrite(MODEM_DTR, LOW);

  delay(3500);  // boot completo del SIM7600
}

static void modem_power_off() {
  // Sul SIM7600 un impulso lungo su PWRKEY spegne il modem.
  digitalWrite(MODEM_PWRKEY, HIGH);
  delay(2500);
  digitalWrite(MODEM_PWRKEY, LOW);
}

/*
 * Controlla lo stato della SIM e inserisce il PIN solo se richiesto.
 */
static bool unlock_sim() {
  const SimStatus status = modem.getSimStatus();

  switch (status) {
    case SIM_READY:
      DEBUG_PRINTLN(F("[GSM] SIM pronta"));
      return true;

    case SIM_LOCKED:
      DEBUG_PRINT(F("[GSM] SIM bloccata, invio PIN..."));
      if (!modem.simUnlock(SIM_PIN)) {
        DEBUG_PRINTLN(F(" FALLITO"));
        return false;
      }
      DEBUG_PRINTLN(F(" OK"));
      delay(2000);  // attesa registrazione dopo lo sblocco
      return true;

    case SIM_ANTITHEFT_LOCKED:
      DEBUG_PRINTLN(F("[GSM] SIM bloccata da anti-furto (serve PUK)"));
      return false;

    default:
      DEBUG_PRINTLN(F("[GSM] SIM non rilevata o guasta"));
      return false;
  }
}

/*
 * Accende il modem, lo registra alla rete e apre la connessione dati.
 */
static bool gsm_connect() {
  DEBUG_PRINTLN(F("[GSM] Accensione SIM7600G-H..."));
  modem_power_on();
  SerialSIM.begin(115200, SERIAL_8N1, MODEM_RX, MODEM_TX);

  if (!modem.restart()) {
    DEBUG_PRINTLN(F("[GSM] Restart del modem fallito"));
    return false;
  }

  if (!unlock_sim()) return false;

  const String imei = modem.getIMEI();
  DEBUG_PRINTF("[GSM] IMEI: %s\n", imei.c_str());

  DEBUG_PRINT(F("[GSM] Attesa rete..."));
  if (!modem.waitForNetwork(NETWORK_TIMEOUT_MS)) {
    DEBUG_PRINTLN(F(" FALLITO"));
    return false;
  }
  DEBUG_PRINT(F(" OK | RSSI="));
  DEBUG_PRINTLN(modem.getSignalQuality());

  DEBUG_PRINTF("[GSM] APN=%s ... ", APN);
  if (!modem.gprsConnect(APN, APN_USER, APN_PASS)) {
    DEBUG_PRINTLN(F("FALLITO"));
    return false;
  }
  DEBUG_PRINT(F("IP="));
  DEBUG_PRINTLN(modem.localIP());
  return true;
}

static void gsm_disconnect() {
  modem.gprsDisconnect();
  delay(200);
  modem_power_off();
}

/*
 * Etichetta mostrata dalla dashboard, ricavata dal sistema radio
 * attualmente in uso (AT+CNSMOD): 1-3 = 2G, 4-7 = 3G, 8+ = LTE.
 * Se il modem non risponde si riporta "n/d" invece di un valore finto.
 */
static const char* network_label() {
  bool auto_report = false;
  int16_t system_mode = 0;
  if (!modem.getNetworkSystemMode(auto_report, system_mode)) return "n/d";
  if (system_mode >= 8) return "LTE";
  if (system_mode >= 4) return "3G";
  if (system_mode >= 1) return "2G";
  return "n/d";
}
#endif

// ============================================================
//  RETE: WiFi (in alternativa al LTE, per le prove)
// ============================================================

#if FEATURE_WIFI
/*
 * Connette la scheda alla rete WiFi indicata sopra.
 * Se e' gia' connessa non fa nulla, cosi' in TEST_MODE la connessione
 * resta attiva tra un ciclo e l'altro.
 */
static bool wifi_connect() {
  if (WiFi.status() == WL_CONNECTED) return true;

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  DEBUG_PRINTF("[WIFI] Connessione a \"%s\"...", WIFI_SSID);

  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED &&
         millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
    delay(250);
    DEBUG_PRINT(F("."));
  }
  DEBUG_PRINTLN();

  if (WiFi.status() != WL_CONNECTED) {
    DEBUG_PRINTF("[WIFI] FALLITO (stato=%d)\n", static_cast<int>(WiFi.status()));
    WiFi.disconnect(true);
    return false;
  }

  DEBUG_PRINTF("[WIFI] OK | IP=%s | RSSI=%d dBm\n",
               WiFi.localIP().toString().c_str(), WiFi.RSSI());
  return true;
}

static void wifi_disconnect() {
  // La connessione resta attiva tra i cicli: riconnettersi ogni volta
  // aggiungerebbe solo latenza alle prove.
}

#if FEATURE_DEEP_SLEEP
static void wifi_power_off() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}
#endif
#endif

// ============================================================
//  ADATTATORE DI RETE (WiFi oppure LTE)
// ============================================================

#if FEATURE_WIFI
static bool link_connect() { return wifi_connect(); }
static void link_disconnect() { wifi_disconnect(); }
// RSSI del WiFi in dBm: la dashboard lo mostra come numero con "WiFi".
static int link_rssi() { return WiFi.RSSI(); }
static const char* link_label() { return "WiFi"; }
#elif FEATURE_CELLULAR
static bool link_connect() { return gsm_connect(); }
static void link_disconnect() { gsm_disconnect(); }
static int link_rssi() { return modem.getSignalQuality(); }
static const char* link_label() { return network_label(); }
#endif

// ============================================================
//  POSIZIONE
// ============================================================

#if FEATURE_GPS
/*
 * Aggiorna la posizione salvata in RTC quando e' "ora" (ogni
 * GPS_EVERY_N cicli). Se il fix non arriva mantiene l'ultima
 * posizione nota e riprova dopo GPS_RETRY_CYCLES cicli.
 */
static void refresh_position_if_due() {
  if (cycles_since_gps < GPS_EVERY_N) {
    cycles_since_gps++;
    return;
  }

  DEBUG_PRINTF("[GPS] Tentativo fix (timeout %lu s)...\n",
               static_cast<unsigned long>(GPS_FIX_TIMEOUT_MS / 1000));

  float lat, lon;
  if (read_gps_fix(lat, lon, GPS_FIX_TIMEOUT_MS)) {
    stored_lat = lat;
    stored_lon = lon;
    cycles_since_gps = 0;
    return;
  }

  DEBUG_PRINTLN(F("[GPS] Mantengo l'ultima posizione nota"));
  cycles_since_gps = GPS_EVERY_N - GPS_RETRY_CYCLES;
}
#endif

// ============================================================
//  MQTT
// ============================================================

#if FEATURE_MQTT
static bool mqtt_connect() {
  mqtt_client.setServer(MQTT_SERVER, MQTT_PORT);
  mqtt_client.setBufferSize(MQTT_BUFFER_SIZE);

  for (int attempt = 1; attempt <= MQTT_RETRY_COUNT; attempt++) {
    DEBUG_PRINTF("[MQTT] Tentativo %d/%d... ", attempt, MQTT_RETRY_COUNT);
    if (mqtt_client.connect(CLIENT_ID)) {
      DEBUG_PRINTLN(F("OK"));
      return true;
    }
    DEBUG_PRINTF("FALLITO (stato=%d)\n", mqtt_client.state());
    if (attempt < MQTT_RETRY_COUNT) delay(MQTT_RETRY_DELAY_MS);
  }
  return false;
}

static bool mqtt_publish(const char* payload, size_t len) {
  if (!mqtt_connect()) return false;

  const bool ok = mqtt_client.publish(
      MQTT_TOPIC, reinterpret_cast<const uint8_t*>(payload),
      static_cast<unsigned int>(len));
  DEBUG_PRINTLN(ok ? F("[MQTT] Pubblicato") : F("[MQTT] Errore di pubblicazione"));

  mqtt_client.disconnect();
  return ok;
}
#endif

// ============================================================
//  PAYLOAD JSON
// ============================================================

/*
 * snprintf "a puntamento": aggiunge testo in coda al buffer e ritorna
 * la nuova lunghezza, senza mai superare size.
 */
static size_t append_format(char* buffer, size_t size, size_t used,
                            const char* format, ...) {
  if (used >= size) return used;

  va_list args;
  va_start(args, format);
  const int written = vsnprintf(buffer + used, size - used, format, args);
  va_end(args);

  if (written < 0) return used;
  const size_t next = used + static_cast<size_t>(written);
  return (next < size) ? next : (size - 1);
}

/*
 * Costruisce il JSON compatibile con Argine.
 * Ritorna 0 se non c'e' alcuna misura di livello valida: in quel caso
 * il messaggio non va inviato (Argine scarterebbe un payload senza
 * misure, quindi meglio non pubblicare affatto).
 */
static size_t build_payload(char* buffer, size_t size, float us_cm,
                            float tof_cm, float lat, float lon, int rssi,
                            const char* net) {
  if (size == 0) return 0;
  buffer[0] = '\0';

  const float level_cm = distance_valid(us_cm) ? us_cm : tof_cm;
  if (!distance_valid(level_cm)) return 0;

  size_t used = append_format(
      buffer, size, 0,
      "{\"client-id\":\"%s\",\"label\":\"%s\",\"lat\":%.6f,\"lon\":%.6f",
      CLIENT_ID, LABEL, lat, lon);

  if (distance_valid(us_cm)) {
    used = append_format(buffer, size, used, ",\"ultrasonic_cm\":%.2f", us_cm);
  }
  if (distance_valid(tof_cm)) {
    used = append_format(buffer, size, used, ",\"tof_cm\":%.2f", tof_cm);
  }

  // Fallback per la dashboard: se mancano gli ultrasuoni il livello
  // viene preso dal ToF. Se gli ultrasuoni ci sono, Argine lo calcola
  // da solo e il campo resta fuori dal payload.
  if (!distance_valid(us_cm)) {
    used = append_format(buffer, size, used, ",\"water_level_cm\":%.2f", level_cm);
  }

  used = append_format(buffer, size, used, ",\"rssi\":%d,\"net\":\"%s\"}", rssi, net);
  return used;
}

/*
 * Costruisce, logga e (se richiesto) pubblica il payload.
 */
static void emit_payload(float us_cm, float tof_cm, float lat, float lon,
                         int rssi, const char* net, bool publish) {
  char payload[PAYLOAD_BUFFER_SIZE];
  const size_t len = build_payload(payload, sizeof(payload), us_cm, tof_cm, lat,
                                   lon, rssi, net);
  if (len == 0) {
    DEBUG_PRINTLN(F("[DATA] Nessuna misura di livello valida: invio saltato"));
    return;
  }

  DEBUG_PRINTF("[DATA] %s\n", payload);

#if FEATURE_MQTT
  if (publish) {
    mqtt_publish(payload, len);
  } else {
    DEBUG_PRINTLN(F("[MQTT] Non pubblicato: rete non connessa"));
  }
#else
  (void)publish;  // senza MQTT il JSON resta solo sulla seriale
#endif
}

// ============================================================
//  CICLO DI MISURA
// ============================================================

#if !FEATURE_TEST_DATA
static void init_sensors() {
#if FEATURE_ULTRASONIC
  pinMode(US_TRIG, OUTPUT);
  digitalWrite(US_TRIG, LOW);
  pinMode(US_ECHO, INPUT);
  DEBUG_PRINTLN(F("[SENS] Ultrasuoni pronti"));
#endif

#if FEATURE_TOF
  tof_ready = tof_begin();
  if (tof_ready) {
    DEBUG_PRINTF("[TOF] %s pronto\n", TOF_NAME);
  } else {
    DEBUG_PRINTF("[TOF] %s non trovato: proseguo senza ToF\n", TOF_NAME);
  }
#endif
}
#endif  // !FEATURE_TEST_DATA

static void run_cycle() {
  // --- 1. Misure -------------------------------------------------
  // Prima della rete: meno rumore elettrico e nessun consumo radio
  // se il sensore non fornisce dati.
  float us_cm = INVALID_DISTANCE;
  float tof_cm = INVALID_DISTANCE;

#if FEATURE_TEST_DATA
  // Dati di prova: i sensori non vengono letti. Il ToF compare nel
  // payload solo se il relativo flag e' attivo, per non inviare campi
  // di sensori che il firmware non gestisce.
  const TestSample& sample = next_test_sample();
  us_cm = FEATURE_ULTRASONIC ? sample.ultrasonic_cm : INVALID_DISTANCE;
  tof_cm = FEATURE_TOF ? sample.tof_cm : INVALID_DISTANCE;
#else
#if FEATURE_ULTRASONIC
  us_cm = measure_ultrasonic();
#endif

#if FEATURE_TOF
  if (tof_ready) {
    tof_cm = tof_measure_cm();
  }
#endif

  DEBUG_PRINTF("[SENS] ultrasuoni=%.2f cm | ToF=%.2f cm\n", us_cm, tof_cm);
#endif

  const float level_cm = distance_valid(us_cm) ? us_cm : tof_cm;
  if (!distance_valid(level_cm)) {
    // Nessun ripiego sui dati di test: un sensore guasto e' un problema
    // diverso e va visto nei log, non mascherato da valori finti.
    DEBUG_PRINTLN(F("[SENS] Misura non valida: nessun dato inviato"));
    return;
  }

  float lat = stored_lat;
  float lon = stored_lon;

  // --- 2. Rete, GPS, pubblicazione -------------------------------
#if FEATURE_WIFI || FEATURE_CELLULAR
  if (!link_connect()) {
    DEBUG_PRINTLN(F("[NET] Connessione fallita"));
    emit_payload(us_cm, tof_cm, lat, lon, 0, "n/d", false);
    return;
  }

#if FEATURE_GPS
  refresh_position_if_due();
  lat = stored_lat;
  lon = stored_lon;
#endif

  emit_payload(us_cm, tof_cm, lat, lon, link_rssi(), link_label(), true);

  link_disconnect();
#else
  // Build senza rete: il JSON si vede sulla seriale (utile in TEST_MODE).
  emit_payload(us_cm, tof_cm, lat, lon, 0, "n/d", false);
#endif
}

// ============================================================
//  DEEP SLEEP
// ============================================================

#if FEATURE_DEEP_SLEEP
static void enter_deep_sleep() {
  DEBUG_PRINTF("[SLEEP] Deep-sleep per %lu s\n",
               static_cast<unsigned long>(SLEEP_SEC));

#if FEATURE_WIFI
  wifi_power_off();
#endif

  Serial.flush();

  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(SLEEP_SEC) * 1000000ULL);
  esp_deep_sleep_start();
}
#endif

// ============================================================
//  SETUP / LOOP
// ============================================================

void setup() {
  Serial.begin(115200);

#if DEBUG_MODE
  // Attesa breve del monitor seriale: senza USB il boot non deve
  // bloccarsi (sul campo la sonda parte a batteria).
  const uint32_t serial_wait_start = millis();
  while (!Serial && millis() - serial_wait_start < 3000) delay(10);
#endif

  boot_count++;
  DEBUG_PRINTF("\n=== Boot #%lu ===\n", static_cast<unsigned long>(boot_count));

#if FEATURE_TEST_DATA
  DEBUG_PRINTLN(F("[TEST] Dati di prova attivi: sensori ignorati"));
#else
  init_sensors();
#endif

  run_cycle();

#if FEATURE_DEEP_SLEEP
  enter_deep_sleep();
#endif
}

void loop() {
#if !FEATURE_DEEP_SLEEP
  // TEST_MODE: ciclo continuo, la seriale resta disponibile.
  delay(CYCLE_DELAY_MS);
  run_cycle();
#endif
}

