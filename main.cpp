#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <driver/i2s.h>

// ===================== SD (SPI) =====================
static constexpr int SD_CS   = 27;
static constexpr int SD_SCK  = 13;
static constexpr int SD_MISO = 32;
static constexpr int SD_MOSI = 14;
static constexpr uint32_t SD_SPI_HZ = 1000000;

SPIClass spi(VSPI);

// ===================== INMP441 (I2S) =====================
// BCLK -> D26, WS -> D25, DATA -> D33
// L/R -> 3.3V (RIGHT)
// =====================
static constexpr int I2S_BCLK = 26;
static constexpr int I2S_LRCK = 25;
static constexpr int I2S_DIN  = 33;
static constexpr i2s_port_t I2S_PORT = I2S_NUM_0;

// ===================== Audio =====================
static constexpr int SAMPLE_RATE = 16000;
static constexpr int RECORD_SEC  = 5;

// WAV header
static void write_wav_header(File &f, uint32_t sample_rate, uint32_t data_bytes) {
  const uint16_t audio_format = 1;
  const uint16_t num_channels = 1;
  const uint16_t bits_per_sample = 16;
  const uint32_t byte_rate = sample_rate * num_channels * (bits_per_sample / 8);
  const uint16_t block_align = num_channels * (bits_per_sample / 8);
  const uint32_t chunk_size = 36 + data_bytes;

  uint8_t h[44];
  memcpy(h + 0, "RIFF", 4);
  h[4]  = (uint8_t)(chunk_size);
  h[5]  = (uint8_t)(chunk_size >> 8);
  h[6]  = (uint8_t)(chunk_size >> 16);
  h[7]  = (uint8_t)(chunk_size >> 24);
  memcpy(h + 8, "WAVE", 4);
  memcpy(h + 12, "fmt ", 4);
  h[16] = 16; h[17] = 0; h[18] = 0; h[19] = 0;
  h[20] = (uint8_t)(audio_format); h[21] = 0;
  h[22] = (uint8_t)(num_channels); h[23] = 0;

  h[24] = (uint8_t)(sample_rate);
  h[25] = (uint8_t)(sample_rate >> 8);
  h[26] = (uint8_t)(sample_rate >> 16);
  h[27] = (uint8_t)(sample_rate >> 24);

  h[28] = (uint8_t)(byte_rate);
  h[29] = (uint8_t)(byte_rate >> 8);
  h[30] = (uint8_t)(byte_rate >> 16);
  h[31] = (uint8_t)(byte_rate >> 24);

  h[32] = (uint8_t)(block_align); h[33] = 0;
  h[34] = (uint8_t)(bits_per_sample); h[35] = 0;

  memcpy(h + 36, "data", 4);
  h[40] = (uint8_t)(data_bytes);
  h[41] = (uint8_t)(data_bytes >> 8);
  h[42] = (uint8_t)(data_bytes >> 16);
  h[43] = (uint8_t)(data_bytes >> 24);

  f.seek(0);
  f.write(h, 44);
}

static bool setup_sd() {
  Serial.println("Init SD...");
  spi.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (!SD.begin(SD_CS, spi, SD_SPI_HZ)) {
    Serial.println("SD init failed!");
    return false;
  }
  Serial.println("SD init OK");
  return true;
}

static void setup_i2s() {
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX);
  cfg.sample_rate = SAMPLE_RATE;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_I2S_MSB;
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 6;
  cfg.dma_buf_len = 256;

  i2s_pin_config_t pins = {};
  pins.bck_io_num = I2S_BCLK;
  pins.ws_io_num = I2S_LRCK;
  pins.data_out_num = -1;
  pins.data_in_num = I2S_DIN;

  i2s_driver_install(I2S_PORT, &cfg, 0, nullptr);
  i2s_set_pin(I2S_PORT, &pins);
  i2s_zero_dma_buffer(I2S_PORT);
}

// То, что у тебя сработало: берём 16 бит из MSB (верхняя половина слова)
static inline int16_t s32_to_s16_msb(int32_t s32) {
  return (int16_t)(s32 >> 16);
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println("Boot");
  if (!setup_sd()) return;

  setup_i2s();
  Serial.println("I2S ready");

  const char *path = "/record.wav";
  SD.remove(path);

  File f = SD.open(path, FILE_WRITE);
  if (!f) {
    Serial.println("Failed to open /record.wav");
    return;
  }

  uint8_t zeros[44] = {0};
  f.write(zeros, 44);

  const uint32_t target_bytes = (uint32_t)SAMPLE_RATE * (uint32_t)RECORD_SEC * 2;
  uint32_t written = 0;

  static uint8_t buf[2048];
  size_t br = 0;

  Serial.print("Recording ");
  Serial.print(RECORD_SEC);
  Serial.println(" sec...");

  // DC removal на RIGHT канале
  int32_t dcR = 0;

  while (written < target_bytes) {
    i2s_read(I2S_PORT, buf, sizeof(buf), &br, portMAX_DELAY);
    if (br < 8) continue;

    for (size_t i = 0; i + 7 < br && written < target_bytes; i += 8) {
      // RIGHT slot = второй 32-bit в паре [L][R]
      int32_t sR = *(int32_t*)(buf + i + 4);

      // DC remove
      dcR = (dcR * 99 + sR) / 100;
      sR -= dcR;

      int16_t s16 = s32_to_s16_msb(sR);

      f.write((uint8_t*)&s16, 2);
      written += 2;
    }
  }

  write_wav_header(f, SAMPLE_RATE, written);
  f.close();

  Serial.println("Done. Saved /record.wav");
}

void loop() {}