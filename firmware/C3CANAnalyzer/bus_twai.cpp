// ============================================================
//  bus_twai.cpp —— ESP32-C3 原生 TWAI 控制器（BUS C）
//  C3 的 TWAI 需要外部收发器（TJA1050/1051 等）
// ============================================================
#include "bus.h"
#include "driver/twai.h"
#include "driver/gpio.h"
#include <esp_timer.h>
// 直接操作 MOD 寄存器做自环自检（见 setSelfTest 的说明）。
// 只依赖 soc/twai_struct.h（寄存器位域定义，属于公开 SOC 头文件），
// 不引 twai_reg.h —— 该头在 3.3.12 的 C3 里不存在。
#include "soc/twai_struct.h"

class TwaiBus : public CanBus {
public:
  bool installed = false;
  bool oneShot = false;
  uint32_t lastHwTxFail = 0, lastHwRxOver = 0;
  uint32_t stuckMsgs = 0, stuckSince = 0;
  twai_timing_config_t tcfg;

  const char *driverName() override { return "TWAI"; }
  bool txOneShot = true;

  // TWAI 用芯片内部时钟源（quanta_resolution_hz），没有外部晶振可设。
  // 这里回报当前量化频率，状态里和 MCP 的 xtal 并列显示，便于确认"这路不是晶振问题"。
  uint32_t quantaHz = 8000000;
  // 运行期可改的 TWAI 引脚。C 路 RX 实测持续为低(显性)，需要现场换脚验证是
  // "外部把 GPIO1 拉低" 还是 "控制器/引脚本身有问题" —— 重烧固件太慢，做成可改的。
  uint8_t pinTx = PIN_TWAI_TX;
  uint8_t pinRx = PIN_TWAI_RX;

  // 换脚：卸驱动 -> 改引脚 -> 重装。返回是否成功。
  bool setPins(uint8_t tx, uint8_t rx) override {
    if (tx == pinTx && rx == pinRx) return true;
    if (installed) { twai_stop(); twai_driver_uninstall(); installed = false; vTaskDelay(pdMS_TO_TICKS(20)); }
    pinTx = tx;
    pinRx = rx;
    return begin(bitrate);
  }
  uint8_t txPin() override { return pinTx; }
  uint8_t rxPin() override { return pinRx; }


  uint32_t refClockHz() override { return quantaHz; }
  bool setRefClock(uint32_t hz) override {
    (void)hz;
    return false;   // 内部时钟，不接受外部指定
  }

  // TWAI 的 ACK 判读必须靠"发送队列是否排空"，不能靠 TEC。
  // 实测（RX 换到悬空 GPIO4 也照旧）：msgs_to_tx 恒为 3 不下降、TEC 恒为 0。
  // 说明帧压根没从控制器发出去，TEC 自然不动 —— 而此时按 TEC 判就会得出
  // "有人 ACK"，完全是假象。判据改为：
  //   队列排空(msgs_to_tx 归 0)  -> 帧真的上了总线
  //   否则                       -> 发送根本没完成，ACK 无从谈起
  void ackProbe(uint8_t &tecBefore, uint8_t &tecAfter,
                uint8_t &recAfter, bool &sent) override {
    tecBefore = tecAfter = recAfter = 0;
    sent = false;
    if (!installed) return;
    twai_status_info_t si;
    if (twai_get_status_info(&si) != ESP_OK) return;

    // 先清空残留队列，避免上一轮卡住的帧干扰
    twai_clear_transmit_queue();
    vTaskDelay(pdMS_TO_TICKS(5));
    if (twai_get_status_info(&si) != ESP_OK) return;

    // 错误计数有残留 -> stop/start 让控制器重新初始化
    if (si.tx_error_counter || si.rx_error_counter) {
      twai_stop();
      vTaskDelay(pdMS_TO_TICKS(5));
      twai_start();
      vTaskDelay(pdMS_TO_TICKS(5));
      if (twai_get_status_info(&si) != ESP_OK) return;
    }
    tecBefore = (uint8_t)(si.tx_error_counter > 255 ? 255 : si.tx_error_counter);
    uint32_t queueBefore = si.msgs_to_tx;

    bool prevOs = txOneShot;
    txOneShot = false;
    uint8_t probe[8] = {0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5};
    bool queued = send(0x7FF, 8, probe, false, false);

    // 观察队列是否排空；排空才说明帧真的发出去了
    bool drained = false;
    for (int k = 0; k < 30; k++) {
      if (twai_get_status_info(&si) != ESP_OK) break;
      if (si.msgs_to_tx <= queueBefore) { drained = true; break; }
      if (si.tx_error_counter >= 128) break;      // 无 ACK，控制器已经在报错
      delay(10);
    }
    if (twai_get_status_info(&si) == ESP_OK) {
      tecAfter = (uint8_t)(si.tx_error_counter > 255 ? 255 : si.tx_error_counter);
      recAfter = (uint8_t)(si.rx_error_counter > 255 ? 255 : si.rx_error_counter);
      // 队列没排空 = 发送未完成，不能当成"发了帧"
      sent = queued && drained;
    }
    txQueueStuck = !drained;
    twai_clear_transmit_queue();
    txOneShot = prevOs;
  }

  // 上一次探测里发送队列是否卡住（上位机/自检要据此给出正确结论）
  bool txQueueStuck = false;
  bool txStuck() override { return txQueueStuck; }

  bool setOneShot(bool on) override { txOneShot = on; return true; }
  bool oneShotEnabled() override { return txOneShot; }

  twai_mode_t hwMode() {
    switch (mode) {
      case BUSMODE_LISTEN:   return TWAI_MODE_LISTEN_ONLY;
      // TWAI 的"回环"就是 self-test：MOD.STM=1，不等 ACK。
      // 注意它只在 install 时生效，所以 beginSelfTest() 必须整驱动重装。
      case BUSMODE_LOOPBACK: return TWAI_MODE_NO_ACK;
      default:               return TWAI_MODE_NORMAL;
    }
  }

  // 自环（self-test）：MOD.STM=1 时控制器不等 ACK、把自己的帧内部回送到 RX。
  // IDF 的 TWAI_MODE_NO_ACK 名义上就是这个语义，但在 C3 + 3.3.x 上实测
  // 只置了 STM 而发送路径仍按正常流程走（等 ACK），于是永远收不到回环帧。
  // 这里直接置位 MOD 的 STM 位（寄存器定义来自 soc/twai_struct.h，公开头文件），
  // 并在结束后清回正常模式。只在 !LOOP / !BENCH 的自检窗口内使用。
  // ---- 控制器自环 ----
  // TWAI 自环有两个必须同时满足的条件，缺一就永远收不到自己的帧：
  //  1) 控制器必须在 self-test 模式（MOD.STM=1，IDF 里对应 TWAI_MODE_NO_ACK）——
  //     这个模式只能在 install 时定，所以 beginSelfTest 要整驱动重装；
  //  2) 发送时 tx_message.ss=1（SRR 自接收请求）。IDF 的 twai_transmit 会把 ss
  //     原样带进硬件，所以这里复用 send() 并临时把 ss 打开即可，不必碰寄存器
  //     （C3 的 twai_struct.h 里没有 TX/RX 缓冲寄存器，寄存器级做法走不通）。
  bool beginSelfTest() override {
    if (!installed) { return false; }
    uint8_t prev = mode;
    twai_stop();
    twai_driver_uninstall();
    installed = false;
    vTaskDelay(pdMS_TO_TICKS(20));
    mode = BUSMODE_LOOPBACK;      // 必须在 begin() 之前设，begin 用 hwMode() 决定 install 模式
    if (!begin(bitrate)) {
      mode = prev;
      return false;
    }
    mode = BUSMODE_LOOPBACK;      // begin() 内部会把 mode 复位成 NORMAL，这里改回来
    return true;
  }

  void endSelfTest() override {
    if (!installed) return;
    twai_stop();
    twai_driver_uninstall();
    installed = false;
    vTaskDelay(pdMS_TO_TICKS(20));
    mode = BUSMODE_NORMAL;
    begin(bitrate);
    setMode(BUSMODE_NORMAL);
  }

  // 自发自收一帧：自环模式下 ss=1 才会把帧送回自己的 RX 队列
  bool selfLoopFrame(uint32_t id, const uint8_t *data, uint8_t dlc) override {
    if (!installed || dlc > 8) return false;
    twai_message_t m = {};
    m.identifier = id & 0x7FF;
    m.extd = 0;
    m.rtr = 0;
    m.data_length_code = dlc;
    // 关键位：twai_message_t 里 ss 与 self 是两个不同的位
    //   ss   = Single Shot（失败不重传）
    //   self = Self Reception Request（自发自收，回环必须置这个）
    // 置错成 ss 时 twai_transmit 会成功返回，但帧永远进不了自己的 RX 队列。
    m.self = 1;
    m.ss = 1;                    // 空台架也别重传
    if (data) memcpy(m.data, data, dlc);
    if (twai_transmit(&m, pdMS_TO_TICKS(20)) != ESP_OK) {
      twai_clear_transmit_queue();
      return false;
    }
    // 等 TX 队列排空（自环不需要 ACK，正常几十微秒）
    twai_status_info_t si;
    uint32_t t0 = millis();
    while (millis() - t0 < 80) {
      if (twai_get_status_info(&si) == ESP_OK && si.msgs_to_tx == 0) break;
      delay(2);
    }
    return true;
  }

  // 直接量 RX 引脚的电气状态，绕开"靠 TEC 推断"这条不可靠路径。
  // 悬空的高阻脚会被读成任意电平（常常是显性低），此时控制器眼里永远有 ACK。
  void pinProbe(String &out) override {
    // 把 TWAI 卸掉，让 GPIO 回到普通输入，才能读真实电平
    bool wasInstalled = installed;
    if (wasInstalled) { twai_stop(); twai_driver_uninstall(); installed = false; }
    uint32_t high = 0, low = 0;
    int8_t first = -1;
    measurePin(pinRx, high, low, first);
    char b[240];
    const char *verdict;
    if (low > 180) verdict = "RX 持续为低(显性) —— 引脚被拉低/收发器无供电/接反，控制器会永远认为有人 ACK";
    else if (low > 20) verdict = "RX 有跳变 —— 线上有信号，或引脚悬空受干扰";
    else verdict = "RX 持续为高(隐性) —— 正常空闲电平";
    snprintf(b, sizeof(b),
             "  GPIO%d(RX) 电平: 高=%lu 低=%lu/200  起始=%d  -> %s\n",
             (int)pinRx, (unsigned long)high, (unsigned long)low,
             (int)first, verdict);
    out += b;
    if (wasInstalled) { begin(bitrate); setMode(BUSMODE_NORMAL); }
  }

  // 轻量状态行：不动驱动、不切模式，直接读当前硬件状态（供 !CSTAT 用）
  void liveStatus(String &out) override {
    twai_status_info_t si;
    if (!installed || twai_get_status_info(&si) != ESP_OK) {
      out += "  TWAI: installed=0\n";
      return;
    }
    char b[220];
    snprintf(b, sizeof(b),
             "  TWAI: state=%s msgs_to_tx=%lu msgs_to_rx=%lu TEC=%lu REC=%lu "
             "tx_failed=%lu arb_lost=%lu bus_err=%lu\n",
             si.state == TWAI_STATE_RUNNING ? "RUNNING" :
             si.state == TWAI_STATE_STOPPED ? "STOPPED" :
             si.state == TWAI_STATE_BUS_OFF ? "BUS_OFF" :
             si.state == TWAI_STATE_RECOVERING ? "RECOVERING" : "?",
             (unsigned long)si.msgs_to_tx, (unsigned long)si.msgs_to_rx,
             (unsigned long)si.tx_error_counter, (unsigned long)si.rx_error_counter,
             (unsigned long)si.tx_failed_count,
             (unsigned long)si.arb_lost_count, (unsigned long)si.bus_error_count);
    out += b;
  }

  // 自检诊断：回环不通用它看控制器到底停在哪一步（状态/队列/错误计数）
  void selfTestInfo(String &out) override {
    out += "  TWAI mode=";
    out += (mode == BUSMODE_LOOPBACK) ? "self-test(NO_ACK)" :
           (mode == BUSMODE_LISTEN ? "listen-only" : "normal");
    out += " installed=";
    out += installed ? "1" : "0";
    if (installed) {
      // 硬件真相：STM 是否真的置上了、RX FIFO 里有没有待取帧。
      // rbs=1 但驱动没交帧 => 取帧路径问题；rbs=0 => 帧根本没回送。
      twai_dev_t *hw = &TWAI;
      out += " stm=";
      out += hw->mode_reg.stm ? "1" : "0";
      out += " rm=";
      out += hw->mode_reg.rm ? "1" : "0";
      out += " rbs=";
      out += hw->status_reg.rbs ? "1" : "0";
      out += " rmc=";
      out += String((unsigned long)hw->rx_message_counter_reg.rmc);
    }
    if (!installed) { out += "  (驱动未安装)\n"; return; }
    twai_status_info_t si;
    if (twai_get_status_info(&si) != ESP_OK) { out += "  status 读取失败\n"; return; }
    out += "  state=";
    switch (si.state) {
      case TWAI_STATE_STOPPED:    out += "STOPPED"; break;
      case TWAI_STATE_RUNNING:    out += "RUNNING"; break;
      case TWAI_STATE_BUS_OFF:    out += "BUS_OFF"; break;
      case TWAI_STATE_RECOVERING: out += "RECOVERING"; break;
      default:                    out += "?"; break;
    }
    out += "  TEC=";
    out += String((unsigned long)si.tx_error_counter);
    out += " REC=";
    out += String((unsigned long)si.rx_error_counter);
    out += " msgs_to_tx=";
    out += String((unsigned long)si.msgs_to_tx);
    out += " msgs_to_rx=";
    out += String((unsigned long)si.msgs_to_rx);
    out += " tx_failed=";
    out += String((unsigned long)si.tx_failed_count);
    out += "\n";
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
    quantaHz = tcfg.quanta_resolution_hz;
    return true;
  }

  bool begin(uint32_t br) override {
    if (!timingFor(br)) return false;

    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
        (gpio_num_t)pinTx, (gpio_num_t)pinRx, hwMode());
    g.tx_queue_len = 24;
    g.rx_queue_len = 32;
    g.alerts_enabled = TWAI_ALERT_BUS_OFF | TWAI_ALERT_ERR_PASS |
                       TWAI_ALERT_RX_QUEUE_FULL | TWAI_ALERT_RX_FIFO_OVERRUN |
                       TWAI_ALERT_TX_FAILED | TWAI_ALERT_BUS_ERROR |
                       TWAI_ALERT_BUS_RECOVERED;
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    // 重入安全：!BUSUP / setMode / setBitrate 都会再走 begin()。
    // 之前只在 install 失败后才 uninstall，而 install 失败时控制器可能仍处于 start 状态，
    // uninstall 会连带着把驱动弄成半死（present 变 0）—— 必须先 stop 再 uninstall。
    if (installed) {
      twai_stop();
      twai_driver_uninstall();
      installed = false;
      vTaskDelay(pdMS_TO_TICKS(20));
    }
    esp_err_t err = twai_driver_install(&g, &tcfg, &f);
    if (err != ESP_OK) {
      twai_stop();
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