// ============================================================
//  bus_twai.cpp —— ESP32-C3 原生 TWAI 控制器（BUS C）
//  C3 的 TWAI 需要外部收发器（TJA1050/1051 等）
// ============================================================
#include "bus.h"
#include "driver/twai.h"
#include "driver/gpio.h"
#include <esp_timer.h>

class TwaiBus : public CanBus {
public:
  bool installed = false;
  bool oneShot = false;
  uint32_t lastHwTxFail = 0, lastHwRxOver = 0;
  uint32_t stuckMsgs = 0, stuckSince = 0;
  twai_timing_config_t tcfg;

  const char *driverName() override { return "TWAI"; }
  bool txOneShot = true;

  void ackProbe(uint8_t &tecBefore, uint8_t &tecAfter,
                uint8_t &recAfter, bool &sent) override {
    tecBefore = tecAfter = recAfter = 0;
    sent = false;
    if (!installed) return;
    twai_status_info_t si;
    if (twai_get_status_info(&si) != ESP_OK) return;
    tecBefore = (uint8_t)(si.tx_error_counter > 255 ? 255 : si.tx_error_counter);

    bool prevOs = txOneShot;
    txOneShot = false;
    uint8_t probe[8] = {0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5};
    sent = send(0x7FF, 8, probe, false, false);
    for (int k = 0; k < 24; k++) {
      if (twai_get_status_info(&si) == ESP_OK) {
        tecAfter = (uint8_t)(si.tx_error_counter > 255 ? 255 : si.tx_error_counter);
        if (tecAfter >= 128) break;
      }
      delay(10);
    }
    if (twai_get_status_info(&si) == ESP_OK) {
      tecAfter = (uint8_t)(si.tx_error_counter > 255 ? 255 : si.tx_error_counter);
      recAfter = (uint8_t)(si.rx_error_counter > 255 ? 255 : si.rx_error_counter);
    }
    twai_clear_transmit_queue();
    txOneShot = prevOs;
  }

  bool setOneShot(bool on) override { txOneShot = on; return true; }
  bool oneShotEnabled() override { return txOneShot; }

  twai_mode_t hwMode() {
    switch (mode) {
      case BUSMODE_LISTEN:   return TWAI_MODE_LISTEN_ONLY;
      case BUSMODE_LOOPBACK: return TWAI_MODE_NO_ACK;   // 无 ACK 发送，用于单机自环测试
      default:               return TWAI_MODE_NORMAL;
    }
  }

  bool timingFor(uint32_t br) {
    // C3 TWAI 时钟 80MHz（APB）。quanta = 80MHz/brp
    // 500k: brp=4 -> 20MHz? 采用 ESP-IDF 标准值：8MHz quanta
    tcfg = {};
    tcfg.clk_src = TWAI_CLK_SRC_DEFAULT;
    switch (br) {
      case 1000000:
        tcfg.quanta_resolution_hz = 8000000; tcfg.tseg_1 = 7;  tcfg.tseg_2 = 2; tcfg.sjw = 1; break;
      case 500000:
        tcfg.quanta_resolution_hz = 8000000; tcfg.tseg_1 = 11; tcfg.tseg_2 = 4; tcfg.sjw = 2; break;
      case 250000:
        tcfg.quanta_resolution_hz = 8000000; tcfg.tseg_1 = 23; tcfg.tseg_2 = 8; tcfg.sjw = 3; break;
      case 125000:
        tcfg.quanta_resolution_hz = 8000000; tcfg.tseg_1 = 47; tcfg.tseg_2 = 16; tcfg.sjw = 8; break;
      case 100000:
        tcfg.quanta_resolution_hz = 8000000; tcfg.tseg_1 = 59; tcfg.tseg_2 = 20; tcfg.sjw = 8; break;
      case 50000:
        tcfg.quanta_resolution_hz = 8000000; tcfg.tseg_1 = 119; tcfg.tseg_2 = 40; tcfg.sjw = 8; break;
      default: return false;
    }
    tcfg.prop_seg = 0;
    return true;
  }

  bool begin(uint32_t br) override {
    if (!timingFor(br)) return false;

    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
        (gpio_num_t)PIN_TWAI_TX, (gpio_num_t)PIN_TWAI_RX, hwMode());
    g.tx_queue_len = 24;
    g.rx_queue_len = 32;
    g.alerts_enabled = TWAI_ALERT_BUS_OFF | TWAI_ALERT_ERR_PASS |
                       TWAI_ALERT_RX_QUEUE_FULL | TWAI_ALERT_RX_FIFO_OVERRUN |
                       TWAI_ALERT_TX_FAILED | TWAI_ALERT_BUS_ERROR |
                       TWAI_ALERT_BUS_RECOVERED;
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    esp_err_t err = twai_driver_install(&g, &tcfg, &f);
    if (err != ESP_OK) {
      // 已安装则先卸载再试（改波特率路径）
      twai_driver_uninstall();
      vTaskDelay(pdMS_TO_TICKS(20));
      err = twai_driver_install(&g, &tcfg, &f);
    }
    if (err != ESP_OK) { ok = false; present = false; return false; }
    installed = true;

    if (twai_start() != ESP_OK) { ok = false; return false; }
    bitrate = br;
    present = true;
    ok = true;
    return true;
  }

  bool setBitrate(uint32_t br) override {
    if (!timingFor(br)) return false;
    uint8_t prevMode = mode;
    twai_stop();
    twai_driver_uninstall();
    installed = false;
    vTaskDelay(pdMS_TO_TICKS(30));
    mode = prevMode;
    if (!begin(br)) return false;
    return setMode(prevMode);
  }

  bool setMode(uint8_t m) override {
    if (m > BUSMODE_ONESHOT) return false;
    uint8_t prev = mode;
    mode = m;
    oneShot = (m == BUSMODE_ONESHOT);
    if (!installed) return false;
    // TWAI 的模式在 install 时固定，改模式必须重装
    twai_stop();
    twai_driver_uninstall();
    installed = false;
    vTaskDelay(pdMS_TO_TICKS(30));
    if (!begin(bitrate)) { mode = prev; return false; }
    return true;
  }

  bool setFilter(uint32_t id, uint32_t mask) override {
    // TWAI 滤波器也在 install 时固定；为简化，使用软件过滤
    softFilterId = id;
    softFilterMask = mask;
    return true;
  }

  bool send(uint32_t id, uint8_t dlc, const uint8_t *data, bool ext, bool rtr) override {
    if (!installed || !ok || !enabled) { st.txFail++; return false; }
    if (mode == BUSMODE_LISTEN) { st.txFail++; return false; }
    if (dlc > 8) dlc = 8;
    twai_message_t m = {};
    m.identifier = id;
    m.extd = ext ? 1 : 0;
    m.rtr = rtr ? 1 : 0;
    m.data_length_code = dlc;
    if (!rtr && data) memcpy(m.data, data, dlc);
    m.ss = txOneShot ? 1 : 0;   // 默认单次：空台架无人 ACK 时不重传，避免队列堵死
    esp_err_t err = twai_transmit(&m, pdMS_TO_TICKS(2));
    if (err == ESP_ERR_TIMEOUT) {
      twai_clear_transmit_queue();
      st.queueFlush++;
      err = twai_transmit(&m, pdMS_TO_TICKS(2));
    }
    if (err != ESP_OK) { st.txFail++; return false; }
    st.tx++;
    return true;
  }

  bool poll(CanFrame &out) override {
    if (!installed) return false;
    twai_message_t m;
    if (twai_receive(&m, 0) != ESP_OK) return false;
    if (!m.extd && m.identifier > 0x7FF) { st.rxNoise++; return false; }
    if (m.data_length_code > 8) { st.rxNoise++; return false; }
    st.rx++;
    out.seq = 0;
    out.t_us = (uint64_t)esp_timer_get_time();
    out.id = m.identifier;
    out.dlc = m.data_length_code > 8 ? 8 : m.data_length_code;
    out.bus = 2;
    out.flags = (uint8_t)((m.extd ? FLAG_EXT : 0) | (m.rtr ? FLAG_RTR : 0));
    memset(out.data, 0, 8);
    if (!m.rtr) memcpy(out.data, m.data, out.dlc);
    return true;
  }

  void service() override {
    if (!installed) return;
    twai_status_info_t si;
    if (twai_get_status_info(&si) != ESP_OK) return;

    // 空台架（无人 ACK）时发送帧会滞留在队列里重试，队列满后
    // twai_transmit 一直超时。检测"队列有货但无进展"就清空，保证注入通道可用。
    if (si.msgs_to_tx > 0) {
      if (si.msgs_to_tx != stuckMsgs) {
        stuckMsgs = si.msgs_to_tx;
        stuckSince = millis();
      } else if (millis() - stuckSince > 120) {
        twai_clear_transmit_queue();
        st.queueFlush++;
        stuckMsgs = 0;
        stuckSince = millis();
      }
    } else {
      stuckMsgs = 0;
      stuckSince = millis();
    }
    st.tec = (uint8_t)(si.tx_error_counter > 255 ? 255 : si.tx_error_counter);
    st.rec = (uint8_t)(si.rx_error_counter > 255 ? 255 : si.rx_error_counter);
    // 注意：不能用驱动计数覆盖 st.txFail（会抹掉本地统计），只累计增量
    if (si.tx_failed_count > lastHwTxFail) {
      st.txFail += (si.tx_failed_count - lastHwTxFail);
      lastHwTxFail = si.tx_failed_count;
    }
    if (si.rx_overrun_count + si.rx_missed_count > lastHwRxOver) {
      st.rxOverrun += (si.rx_overrun_count + si.rx_missed_count - lastHwRxOver);
      lastHwRxOver = si.rx_overrun_count + si.rx_missed_count;
    }
    if (si.state == TWAI_STATE_BUS_OFF) {
      st.busOff++;
      st.lastErrMs = millis();
      twai_initiate_recovery();
    } else if (si.state == TWAI_STATE_RECOVERING) {
      // 等待自动恢复
    } else if (si.state == TWAI_STATE_STOPPED) {
      twai_start();
    }
  }
};

static TwaiBus sBusC;

void busRegisterTwai() { gBus[2] = &sBusC; }