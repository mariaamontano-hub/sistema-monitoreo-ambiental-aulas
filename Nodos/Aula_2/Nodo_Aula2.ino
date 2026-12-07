/******************************************************************************
 *                     FIRMWARE DEL NODO DE MONITOREO AMBIENTAL
 *                Sistema de Monitoreo Ambiental en Aulas
 *                           Smart Campus UNL
 *------------------------------------------------------------------------------
 * Trabajo de Titulación previo a la obtención del título de
 * Ingeniera en Telecomunicaciones
 *
 * Universidad Nacional de Loja
 * Carrera de Ingeniería en Telecomunicaciones
 *
 * Autora  : Maria Andreina Montaño Rojas
 * Año     : 2026
 * Versión : 1.0
 *------------------------------------------------------------------------------
 *
 * DESCRIPCIÓN
 * Este firmware implementa un nodo de monitoreo ambiental basado en la placa
 * Heltec WiFi LoRa 32 V3. El nodo adquiere información de temperatura,
 * humedad relativa, concentración de dióxido de carbono (CO₂), nivel de
 * iluminación, nivel sonoro y detección de movimiento mediante sensores
 * ambientales integrados.
 *
 * Las mediciones obtenidas son encapsuladas en formato JSON y transmitidas
 * mediante tecnología LoRa hacia el gateway del sistema. Posteriormente, el
 * gateway reenvía la información al servidor desarrollado con Django, donde
 * los datos son procesados, almacenados en una base de datos PostgreSQL y
 * visualizados mediante un dashboard web para el monitoreo de las condiciones
 * ambientales de las aulas.
 *
 * VARIABLES MONITOREADAS
 *  • Temperatura y humedad relativa (SHT31)
 *  • Concentración de dióxido de carbono - CO₂ (MH-Z19C)
 *  • Nivel de iluminación (BH1750)
 *  • Nivel sonoro relativo (INMP441)
 *  • Detección de movimiento (HC-SR501)
 *
 * HARDWARE EMPLEADO
 *  • Heltec WiFi LoRa 32 V3
 *  • Sensor SHT31
 *  • Sensor MH-Z19C
 *  • Sensor BH1750
 *  • Micrófono digital INMP441
 *  • Sensor PIR HC-SR501
 *
 * FUNCIONAMIENTO GENERAL
 *  1. Inicializa la comunicación con todos los sensores.
 *  2. Adquiere periódicamente las variables ambientales.
 *  3. Procesa y valida las mediciones obtenidas.
 *  4. Construye un paquete de datos en formato JSON.
 *  5. Transmite la información al gateway mediante LoRa.
 *  6. Actualiza la información mostrada en la pantalla OLED.
 *
 * OBSERVACIONES
 *  • Este firmware es utilizado por los dos nodos implementados en el
 *    proyecto (Aula 1 y Aula 2).
 *  • La única diferencia entre ambos corresponde a las constantes NODO_ID,
 *    AULA_ID e INTERVALO_ENVIO, utilizadas para identificar el origen de
 *    cada medición y para evitar colisiones en el canal LoRa.
 *  • ESTE ARCHIVO CORRESPONDE AL NODO DEL AULA 2. Ambos nodos comparten el
 *    mismo canal LoRa (misma frecuencia, SF, BW y Sync Word), por lo que si
 *    los dos transmitieran exactamente cada 15 segundos, sus paquetes
 *    terminarían coincidiendo en el aire una y otra vez ("colisión LoRa":
 *    el gateway recibe una mezcla de ambas señales y no logra decodificar
 *    ninguna correctamente). Para evitarlo, el nodo del Aula 2 transmite
 *    cada 17 segundos en lugar de 15: al no ser múltiplos exactos entre sí,
 *    las transmisiones de ambos nodos se van desfasando con el tiempo en
 *    vez de repetirse siempre en el mismo instante.
 *
 ******************************************************************************/
#include <heltec_unofficial.h>
#include <Wire.h>
#include <BH1750.h>
#include <Adafruit_SHT31.h>
#include <driver/i2s.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
// ================= CONFIGURACION LORA =================
// Debe coincidir exactamente con la configuracion del gateway.
#define FRECUENCIA_LORA 915.0   // MHz (banda ISM usada en la region)
#define ANCHO_BANDA     125.0   // kHz
#define SPREADING       7       // Spreading Factor (SF7)
#define CODING_RATE     5       // Coding Rate 4/5
#define SYNC_WORD       0x12    // Palabra de sincronizacion de la red privada
#define POTENCIA_TX     14      // dBm

// Identificadores del nodo: UNICO valor que cambia entre Aula 1 y Aula 2.
const char* NODO_ID = "nodo_02";
const char* AULA_ID = "Aula 2";

// Intervalo entre transmisiones LoRa (ms).
// IMPORTANTE: en el nodo del Aula 1 este valor es 15000 (15 s). Aqui se usa
// 17000 (17 s) a proposito, para evitar que ambos nodos transmitan siempre
// al mismo tiempo y colisionen en el canal LoRa (ver observaciones arriba).
// Si en el futuro se agregan mas nodos, cada uno deberia tener tambien un
// intervalo ligeramente distinto (ej. 15000, 17000, 19000...).
#define INTERVALO_ENVIO 17000
unsigned long tUltimoEnvio = 0;

// ================= BUS I2C =================

#define SDA_SENSORES 41
#define SCL_SENSORES 42

TwoWire I2C_Sensores = TwoWire(1);
BH1750 lightMeter;
Adafruit_SHT31 sht31 = Adafruit_SHT31(&I2C_Sensores);

bool bh_ok = false;
bool sht_ok = false;

// ================= SENSOR CO2 =================

#define CO2_RX 6
#define CO2_TX 7

HardwareSerial CO2Serial(1);

byte cmdCO2[9] = {
  0xFF, 0x01, 0x86,
  0x00, 0x00, 0x00,
  0x00, 0x00, 0x79
};

// ================= SENSOR PIR =================

#define PIR_PIN 4
#define TIEMPO_RETENCION 8000
#define TIEMPO_CONFIRMACION 300

bool estadoMovimiento = false;
unsigned long ultimoMovimiento = 0;
unsigned long inicioDeteccion = 0;
bool detectando = false;

// ================= MICROFONO INMP441 =================

#define I2S_SCK_PIN 47
#define I2S_WS_PIN  48
#define I2S_SD_PIN  5
#define I2S_PORT I2S_NUM_0

#define SAMPLE_RATE 16000
#define BUFFER_SAMPLES 2048

#define BIT_SHIFT 8
#define FULL_SCALE 8388608.0f

// Se conservan los valores de correccion originales.
// Deben validarse mediante calibracion con un sonometro.
#define DB_OFFSET 82.0f
#define CALIBRACION_DB 0.0f
#define SENSIBILIDAD_DB 14.0f

#define NOISE_FLOOR 30.0f

int32_t sBuffer[BUFFER_SAMPLES];

double sumaEnergiaRuido = 0.0;
uint64_t totalMuestrasRuido = 0;

SemaphoreHandle_t mutexRuido = NULL;

float ruidoDB = NOISE_FLOOR;

bool i2s_ok = false;
bool lora_ok = false;

// ================= VARIABLES DE LECTURA =================

float temperatura = NAN;
float humedad = NAN;
float lux = -1.0f;

int co2ppm = -1;
bool movimiento = false;

// ================= CLASIFICACION =================

String estadoTemperatura(float t) {
  if (isnan(t)) return "SIN_DATO";
  if (t >= 20 && t <= 26) return "NORMAL";
  if ((t >= 18 && t < 20) || (t > 26 && t <= 28)) {
    return "ADVERTENCIA";
  }
  return "CRITICO";
}

String estadoHumedad(float h) {
  if (isnan(h)) return "SIN_DATO";
  if (h >= 30 && h <= 60) return "NORMAL";
  if (h > 60 && h <= 70) return "ADVERTENCIA";
  return "CRITICO";
}

String estadoRuido(float db) {
  if (db <= 35) return "NORMAL";
  if (db <= 50) return "ADVERTENCIA";
  return "CRITICO";
}

String estadoLux(float l) {
  if (l < 0) return "SIN_DATO";
  if (l >= 300 && l <= 500) return "NORMAL";
  if ((l >= 200 && l < 300) || (l > 500 && l <= 750)) {
    return "ADVERTENCIA";
  }
  return "CRITICO";
}

// ================= LECTURA CO2 =================

int leerCO2() {
  byte response[9];

  while (CO2Serial.available()) {
    CO2Serial.read();
  }

  CO2Serial.write(cmdCO2, 9);
  CO2Serial.flush();

  unsigned long start = millis();
  int i = 0;

  while (millis() - start < 1000) {
    if (CO2Serial.available()) {
      response[i++] = CO2Serial.read();
      if (i == 9) break;
    }
  }

  if (i != 9) return -1;

  if (response[0] != 0xFF || response[1] != 0x86) {
    return -2;
  }

  int checksum = 0;
  for (int j = 1; j < 8; j++) {
    checksum += response[j];
  }

  checksum = 0xFF - (checksum & 0xFF) + 1;

  if ((byte)checksum != response[8]) {
    return -3;
  }

  int ppm = response[2] * 256 + response[3];

  return ppm;
}

// ================= LECTURA PIR =================

bool leerPIR() {
  bool lectura = digitalRead(PIR_PIN);

  if (lectura == HIGH) {
    if (!detectando) {
      detectando = true;
      inicioDeteccion = millis();
    }

    if (millis() - inicioDeteccion > TIEMPO_CONFIRMACION) {
      ultimoMovimiento = millis();

      if (!estadoMovimiento) {
        estadoMovimiento = true;
        Serial.println("Movimiento detectado");
      }
    }
  } else {
    detectando = false;
  }

  if (estadoMovimiento &&
      millis() - ultimoMovimiento > TIEMPO_RETENCION) {
    estadoMovimiento = false;
    Serial.println("Sin movimiento");
  }

  return estadoMovimiento;
}

// ================= CONFIGURACION I2S =================

bool iniciarI2S() {
  const i2s_config_t cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 512,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0
  };

  if (i2s_driver_install(I2S_PORT, &cfg, 0, NULL) != ESP_OK) {
    return false;
  }

  const i2s_pin_config_t pins = {
    .bck_io_num = I2S_SCK_PIN,
    .ws_io_num = I2S_WS_PIN,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_SD_PIN
  };

  if (i2s_set_pin(I2S_PORT, &pins) != ESP_OK) {
    return false;
  }

  i2s_zero_dma_buffer(I2S_PORT);

  return true;
}

// ================= TAREA DE CAPTURA DE AUDIO =================

// Esta tarea captura audio continuamente, independientemente
// de las lecturas de los demas sensores.

void tareaCapturaRuido(void* parameter) {
  while (true) {
    size_t bytes_leidos = 0;

    esp_err_t resultado = i2s_read(
      I2S_PORT,
      sBuffer,
      sizeof(sBuffer),
      &bytes_leidos,
      pdMS_TO_TICKS(300)
    );

    if (resultado == ESP_OK &&
        bytes_leidos >= sizeof(int32_t)) {

      int n = bytes_leidos / sizeof(int32_t);

      double suma = 0.0;

      // Primera pasada: calcular la media del bloque.
      for (int i = 0; i < n; i++) {
        int32_t muestra = sBuffer[i] >> BIT_SHIFT;
        suma += muestra;
      }

      double media = suma / n;

      // Segunda pasada: calcular energia de la señal sin DC.
      double energiaBloque = 0.0;

      for (int i = 0; i < n; i++) {
        int32_t muestra = sBuffer[i] >> BIT_SHIFT;
        double centrada = muestra - media;

        energiaBloque += centrada * centrada;
      }

      // Acumular energia y numero de muestras de forma segura.
      if (mutexRuido != NULL) {
        if (xSemaphoreTake(mutexRuido, portMAX_DELAY) == pdTRUE) {
          sumaEnergiaRuido += energiaBloque;
          totalMuestrasRuido += n;

          xSemaphoreGive(mutexRuido);
        }
      }

    } else {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
}

// ================= CALCULO ENERGETICO CADA 15 SEGUNDOS =================

void actualizarRuidoVentana() {
  double energia;
  uint64_t muestras;

  if (mutexRuido == NULL) return;

  // Copiar y reiniciar los acumuladores.
  if (xSemaphoreTake(mutexRuido, portMAX_DELAY) == pdTRUE) {
    energia = sumaEnergiaRuido;
    muestras = totalMuestrasRuido;

    sumaEnergiaRuido = 0.0;
    totalMuestrasRuido = 0;

    xSemaphoreGive(mutexRuido);
  } else {
    return;
  }

  if (muestras == 0) {
    Serial.println("[INMP441] No hay muestras disponibles");
    return;
  }

  double rms = sqrt(energia / (double)muestras);

  Serial.print("[INMP441] Muestras acumuladas: ");
  Serial.println((unsigned long)muestras);

  Serial.print("[INMP441] RMS de la ventana: ");
  Serial.println(rms, 2);

  if (rms < 1.0) {
    ruidoDB = NOISE_FLOOR;
  } else {
    float db = 20.0f * log10f((float)rms / FULL_SCALE)
               + DB_OFFSET
               + CALIBRACION_DB
               + SENSIBILIDAD_DB;

    if (db < NOISE_FLOOR) {
      db = NOISE_FLOOR;
    }

    ruidoDB = db;
  }

  Serial.print("[INMP441] Nivel sonoro estimado: ");
  Serial.print(ruidoDB, 2);
  Serial.println(" dB");
}

// ================= INICIALIZACION LORA =================

void iniciarLoRa() {
  int state = radio.begin();

  if (state == RADIOLIB_ERR_NONE) {
    lora_ok = true;
    Serial.println("LoRa iniciado correctamente");
  } else {
    lora_ok = false;
    Serial.print("Error iniciando LoRa: ");
    Serial.println(state);
    return;
  }

  radio.setFrequency(FRECUENCIA_LORA);
  radio.setBandwidth(ANCHO_BANDA);
  radio.setSpreadingFactor(SPREADING);
  radio.setCodingRate(CODING_RATE);
  radio.setSyncWord(SYNC_WORD);
  radio.setOutputPower(POTENCIA_TX);

  Serial.println("Configuracion LoRa:");
  Serial.println("Frecuencia: 915 MHz");
  Serial.println("BW: 125 kHz");
  Serial.println("SF: 7");
  Serial.println("CR: 4/5");
  Serial.println("SyncWord: 0x12");
}

// ================= CREACION JSON =================

String crearJSON() {
  float tEnv = isnan(temperatura) ? -99.0f : temperatura;
  float hEnv = isnan(humedad) ? -99.0f : humedad;
  float lEnv = lux < 0 ? -1.0f : lux;

  String json = "{";

  json += "\"nodo\":\"" + String(NODO_ID) + "\",";
  json += "\"aula\":\"" + String(AULA_ID) + "\",";
  json += "\"temperatura\":" + String(tEnv, 2) + ",";
  json += "\"humedad\":" + String(hEnv, 2) + ",";
  json += "\"co2\":" + String(co2ppm) + ",";
  json += "\"iluminacion\":" + String(lEnv, 1) + ",";
  json += "\"ruido\":" + String(ruidoDB, 1) + ",";
  json += "\"movimiento\":" + String(movimiento ? "true" : "false");

  json += "}";

  return json;
}

// ================= ENVIO LORA =================

void enviarLoRa() {
  if (!lora_ok) {
    Serial.println("[LoRa] No iniciado. No se envio paquete.");
    return;
  }

  String json = crearJSON();

  int state = radio.transmit(json);

  Serial.println("[JSON LoRa] " + json);

  if (state == RADIOLIB_ERR_NONE) {
    Serial.println("[LoRa] Paquete enviado correctamente");
  } else {
    Serial.print("[LoRa] Error enviando paquete: ");
    Serial.println(state);
  }
}

// ================= PANTALLA OLED =================

void actualizarOLED() {
  display.clear();
  display.setFont(ArialMT_Plain_10);

  display.drawString(0, 0, "CO2: " + String(co2ppm) + " ppm");

  String strT = isnan(temperatura)
                ? "T:--"
                : "T:" + String(temperatura, 1) + "C";

  String strH = isnan(humedad)
                ? "H:--"
                : "H:" + String(humedad, 0) + "%";

  display.drawString(0, 12, strT + "  " + strH);
  display.drawString(0, 24, "Lux: " + String(lux, 0) + " lx");
  display.drawString(0, 36, "Ruido est.: " + String(ruidoDB, 1) + " dB");
  display.drawString(0, 48, "Mov: " + String(movimiento ? "SI" : "NO"));

  display.display();
}

// ================= SETUP =================

void setup() {
  heltec_setup();
  heltec_ve(true);

  Serial.begin(115200);
  delay(1000);

  Serial.println("================================");
  Serial.println(" NODO AMBIENTAL LORA TX");
  Serial.println(" Sensores -> LoRa -> Receptor");
  Serial.println("================================");

  iniciarLoRa();

  pinMode(PIR_PIN, INPUT);
  Serial.println("PIR HC-SR501: GPIO4");

  CO2Serial.begin(9600, SERIAL_8N1, CO2_RX, CO2_TX);
  Serial.println("MH-Z19C: RX GPIO6 / TX GPIO7");

  I2C_Sensores.begin(SDA_SENSORES, SCL_SENSORES, 100000);

  sht_ok = sht31.begin(0x44);

  bh_ok = lightMeter.begin(
    BH1750::CONTINUOUS_HIGH_RES_MODE,
    0x23,
    &I2C_Sensores
  );

  if (!bh_ok) {
    bh_ok = lightMeter.begin(
      BH1750::CONTINUOUS_HIGH_RES_MODE,
      0x5C,
      &I2C_Sensores
    );
  }

  Serial.println(sht_ok ? "SHT31 detectado" : "ERROR SHT31");
  Serial.println(bh_ok ? "BH1750 detectado" : "ERROR BH1750");

  // Inicializar microfono.
  i2s_ok = iniciarI2S();

  if (i2s_ok) {
    mutexRuido = xSemaphoreCreateMutex();

    if (mutexRuido != NULL) {
      i2s_start(I2S_PORT);

      BaseType_t tareaCreada = xTaskCreate(
        tareaCapturaRuido,
        "CapturaRuido",
        6144,
        NULL,
        2,
        NULL
      );

      if (tareaCreada == pdPASS) {
        Serial.println("INMP441 iniciado correctamente.");
        Serial.println("Captura de audio continua activada.");
        Serial.println("Pines: SCK=47, WS=48, SD=5, L/R=GND");
      } else {
        i2s_ok = false;
        Serial.println("ERROR creando tarea de captura de audio.");
      }

    } else {
      i2s_ok = false;
      Serial.println("ERROR creando mutex del microfono.");
    }

  } else {
    Serial.println("ERROR: No se pudo inicializar INMP441.");
  }

  display.clear();
  display.setFont(ArialMT_Plain_10);
  display.drawString(0, 0, "Nodo LoRa TX");
  display.drawString(0, 15, lora_ok ? "LoRa OK" : "ERROR LoRa");
  display.drawString(0, 30, "Iniciando sensores");
  display.display();

  delay(2000);

  tUltimoEnvio = millis();
}

// ================= LOOP =================

void loop() {
  heltec_loop();

  // Lectura CO2.
  int lecturaCO2 = leerCO2();

  if (lecturaCO2 >= 350 && lecturaCO2 <= 5000) {
    co2ppm = lecturaCO2;
  }

  // Lectura PIR.
  movimiento = leerPIR();

  // Lectura temperatura y humedad.
  if (sht_ok) {
    float t = sht31.readTemperature();
    float h = sht31.readHumidity();

    if (!isnan(t)) temperatura = t;
    if (!isnan(h)) humedad = h;
  }

  // Lectura iluminacion.
  if (bh_ok) {
    float lecturaLux = lightMeter.readLightLevel();

    if (lecturaLux >= 0) {
      lux = lecturaLux;
    }
  }

  // Resumen por consola cada 5 segundos.
  static unsigned long tSerial = 0;

  if (millis() - tSerial >= 5000) {
    tSerial = millis();

    Serial.println("-------------");

    Serial.print("Temperatura: ");
    Serial.print(temperatura);
    Serial.print(" C | ");
    Serial.println(estadoTemperatura(temperatura));

    Serial.print("Humedad: ");
    Serial.print(humedad);
    Serial.print(" % | ");
    Serial.println(estadoHumedad(humedad));

    Serial.print("CO2: ");
    Serial.print(co2ppm);
    Serial.println(" ppm");

    Serial.print("Lux: ");
    Serial.print(lux);
    Serial.print(" lx | ");
    Serial.println(estadoLux(lux));

    Serial.print("Ruido estimado: ");
    Serial.print(ruidoDB);
    Serial.print(" dB | ");
    Serial.println(estadoRuido(ruidoDB));

    Serial.print("Movimiento: ");
    Serial.println(movimiento ? "SI" : "NO");
  }

  actualizarOLED();

  // Actualizar ruido y transmitir cada 15 segundos.
  if (millis() - tUltimoEnvio >= INTERVALO_ENVIO) {
    tUltimoEnvio = millis();

    // Calcular el nivel sonoro de la ventana terminada.
    actualizarRuidoVentana();

    // Enviar el JSON con la nueva medicion.
    enviarLoRa();

    // Actualizar OLED con el nuevo valor de ruido.
    actualizarOLED();
  }

  delay(50);
}
