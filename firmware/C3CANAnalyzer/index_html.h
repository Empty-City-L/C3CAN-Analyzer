#pragma once
// 内嵌 Web UI（PROGMEM）。与 pc/ 上位机功能对齐，但零依赖、可脱机使用。
static const char INDEX_HTML[] PROGMEM = R"HTMLPAGE(<!DOCTYPE html><html lang="zh-CN"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>C3CAN Analyzer</title>
<style>
*{box-sizing:border-box}
body{background:#0d1117;color:#c9d1d9;font:13px/1.55 -apple-system,"Segoe UI",Roboto,"Microsoft YaHei",sans-serif;margin:0}
header{padding:10px 14px;background:#161b22;border-bottom:1px solid #232a34;display:flex;gap:10px;align-items:center;flex-wrap:wrap}
h1{font-size:14px;margin:0;font-weight:600;color:#e6edf3}
.pill{padding:3px 9px;border-radius:20px;background:#1d232c;border:1px solid #2a323d;font-size:11px;font-family:ui-monospace,Consolas,monospace}
.pill b{color:#7ee787}.pill.bad b{color:#ff6b6b}.pill.warn b{color:#f0b429}
nav{display:flex;gap:1px;padding:0 12px;background:#11161c;border-bottom:1px solid #232a34;overflow-x:auto}
nav button{background:none;border:0;border-bottom:2px solid transparent;color:#8b949e;padding:10px 14px;cursor:pointer;font-size:12px;white-space:nowrap}
nav button.on{color:#58a6ff;border-bottom-color:#58a6ff}
main{padding:12px;max-width:1400px;margin:0 auto}
section{display:none}section.on{display:block}
.card{background:#161b22;border:1px solid #232a34;border-radius:8px;padding:11px;margin-bottom:10px}
.card h2{font-size:11px;color:#8b949e;margin:0 0 9px;text-transform:uppercase;letter-spacing:.7px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(105px,1fr));gap:7px}
.stat{background:#10151b;border:1px solid #222a33;border-radius:6px;padding:7px 9px}
.stat .k{font-size:10px;color:#768390}
.stat .v{font-size:17px;font-family:ui-monospace,Consolas,monospace;color:#e6edf3}
.stat .v small{font-size:10px;color:#768390}
.stat.ok .v{color:#7ee787}.stat.warn .v{color:#f0b429}.stat.bad .v{color:#ff6b6b}
button.act{background:#238636;border:1px solid #2ea043;color:#fff;border-radius:5px;padding:7px 13px;cursor:pointer;font-size:12px;font-weight:600}
button.ghost{background:#21262d;border:1px solid #30363d;color:#c9d1d9;border-radius:5px;padding:7px 11px;cursor:pointer;font-size:12px}
button.danger{background:#b62324;border:1px solid #d03536;color:#fff;border-radius:5px;padding:7px 12px;cursor:pointer;font-size:12px}
button:disabled{opacity:.45;cursor:not-allowed}
input,select{background:#0d1117;border:1px solid #30363d;color:#c9d1d9;border-radius:5px;padding:5px 8px;font-family:ui-monospace,Consolas,monospace;font-size:12px}
input[type=checkbox]{width:auto}
label.f{display:flex;flex-direction:column;gap:3px;font-size:10px;color:#8b949e}
label.i{display:inline-flex;gap:5px;align-items:center;font-size:12px;color:#8b949e}
.row{display:flex;flex-wrap:wrap;gap:8px;align-items:flex-end;margin:6px 0}
table{width:100%;border-collapse:collapse;font-family:ui-monospace,Consolas,monospace;font-size:12px}
th{text-align:left;color:#768390;font-weight:500;padding:5px 7px;border-bottom:1px solid #232a34;font-size:10px;position:sticky;top:0;background:#161b22;cursor:pointer;user-select:none}
td{padding:3px 7px;border-bottom:1px solid #1b212a;white-space:nowrap}
tr.rx td{color:#9ad1ff}tr.tx td{color:#7ee787}
tr.sel{background:#1f2937}
.log{height:420px;overflow:auto;border:1px solid #222a33;border-radius:6px;background:#0d1117}
pre{background:#0d1117;border:1px solid #222a33;border-radius:6px;padding:9px;font-size:11px;overflow:auto;margin:0;max-height:340px;white-space:pre-wrap}
.mut{color:#768390}.ok{color:#7ee787}.bad{color:#ff6b6b}.warn{color:#f0b429}
.kv{display:grid;grid-template-columns:120px 1fr;gap:3px 9px;font-family:ui-monospace,Consolas,monospace;font-size:11.5px}
.kv .k{color:#768390}
canvas{background:#0d1117;border:1px solid #222a33;border-radius:6px;width:100%;height:220px}
.bar{height:5px;background:#21262d;border-radius:3px;overflow:hidden}
.bar i{display:block;height:100%;background:#2ea043}
.flex{display:flex;gap:10px;flex-wrap:wrap}
.flex>*{flex:1;min-width:260px}
</style></head><body>

<header>
  <h1>C3CAN Analyzer</h1>
  <span class="pill" id="pBusA">A <b id="hA">-</b></span>
  <span class="pill" id="pBusB">B <b id="hB">-</b></span>
  <span class="pill" id="pBusC">C <b id="hC">-</b></span>
  <span class="pill" id="pSim">模拟 <b id="hSim">停</b></span>
  <span class="pill" id="pTopo">拓扑 <b id="hTopo">-</b></span>
  <span class="pill">堆 <b id="hHeap">-</b></span>
  <span class="pill">运行 <b id="hUp">-</b></span>
  <span class="mut" id="hLive" style="margin-left:auto;font-size:11px"></span>
</header>

<nav>
  <button class="on" data-t="mon">总线监控</button>
  <button data-t="ids">ID 汇总</button>
  <button data-t="sim">报文模拟</button>
  <button data-t="exp">验收测试</button>
  <button data-t="cyc">周期发送</button>
  <button data-t="gw">网关</button>
  <button data-t="diag">诊断</button>
  <button data-t="conf">配置</button>
</nav>

<main>
<!-- ========== 监控 ========== -->
<section id="tab-mon" class="on">
  <div class="card"><div class="grid">
    <div class="stat ok"><div class="k">A 收帧/s</div><div class="v" id="sRxA">0</div></div>
    <div class="stat ok"><div class="k">A 发帧/s</div><div class="v" id="sTxA">0</div></div>
    <div class="stat ok"><div class="k">B 收帧/s</div><div class="v" id="sRxB">0</div></div>
    <div class="stat ok"><div class="k">B 发帧/s</div><div class="v" id="sTxB">0</div></div>
    <div class="stat ok"><div class="k">C 收帧/s</div><div class="v" id="sRxC">0</div></div>
    <div class="stat ok"><div class="k">C 发帧/s</div><div class="v" id="sTxC">0</div></div>
    <div class="stat" id="cErrA"><div class="k">A TEC/REC</div><div class="v" id="sErrA">0<small>/0</small></div></div>
    <div class="stat" id="cErrC"><div class="k">C TEC/REC</div><div class="v" id="sErrC">0<small>/0</small></div></div>
    <div class="stat"><div class="k">A 负载</div><div class="v" id="sLdA">0<small>%</small></div></div>
    <div class="stat"><div class="k">C 负载</div><div class="v" id="sLdC">0<small>%</small></div></div>
    <div class="stat"><div class="k">环形缓存</div><div class="v" id="sRing">0</div></div>
    <div class="stat"><div class="k">丢弃</div><div class="v" id="sDrop">0</div></div>
  </div></div>

  <div class="card">
    <div class="row">
      <label class="i"><input type="checkbox" id="cbA" checked> A</label>
      <label class="i"><input type="checkbox" id="cbB" checked> B</label>
      <label class="i"><input type="checkbox" id="cbC" checked> C</label>
      <label class="i"><input type="checkbox" id="cbTx" checked> 显示 TX</label>
      <label class="f">ID 过滤<input id="flt" size="8" placeholder="399 或 39*"></label>
      <label class="i"><input type="checkbox" id="cbAuto" checked> 自动滚动</label>
      <button class="ghost" id="btnPause">暂停</button>
      <button class="ghost" id="btnClear">清空</button>
      <button class="ghost" id="btnCsv">导出 CSV</button>
      <span class="mut" id="logInfo" style="margin-left:auto"></span>
    </div>
    <div class="log" id="log"><table><thead><tr>
      <th style="width:74px">时间</th><th style="width:34px">向</th><th style="width:30px">总线</th>
      <th style="width:62px">ID</th><th style="width:36px">DLC</th><th>数据</th><th>解码</th>
    </tr></thead><tbody id="tb"></tbody></table></div>
  </div>

  <div class="card">
    <h2>手动发送</h2>
    <div class="row">
      <label class="f">总线<select id="txBus"><option>A</option><option>B</option><option>C</option></select></label>
      <label class="f">ID (HEX)<input id="txId" value="399" size="7"></label>
      <label class="f">DLC<input id="txDlc" value="8" size="3"></label>
      <label class="f">数据 (HEX)<input id="txData" value="05 00 00 00 00 A0 00 9F" size="30"></label>
      <label class="i"><input type="checkbox" id="txExt"> 扩展帧</label>
      <button class="act" id="btnSend">发送</button>
      <span class="mut" id="sendMsg"></span>
    </div>
  </div>
</section>

<!-- ========== ID 汇总 ========== -->
<section id="tab-ids">
  <div class="card">
    <div class="row">
      <button class="ghost" id="btnIdRefresh">刷新</button>
      <label class="i"><input type="checkbox" id="cbIdAuto" checked> 每秒自动刷新</label>
      <span class="mut" id="idInfo"></span>
    </div>
    <div style="max-height:560px;overflow:auto">
      <table><thead><tr><th>总线</th><th>ID</th><th>计数</th><th>周期 ms</th><th>抖动 ms</th><th>DLC</th><th>TX</th><th>最新数据</th></tr></thead>
      <tbody id="idTb"></tbody></table>
    </div>
  </div>
</section>

<!-- ========== 模拟 ========== -->
<section id="tab-sim">
  <div class="card">
    <h2>车辆报文模拟（喂 T2CAN / P4CAN）</h2>
    <div class="row">
      <label class="f">档位<select id="simProfile">
        <option value="3can">3CAN（A=CHASSIS，B=BODY/VEH，C=PARTY 三路全打）</option>
        <option value="t2can">T2CAN（A=0x399/0x39B，C=0x370/0x257）</option>
        <option value="p4can">P4CAN（高频，A+C 全量）</option>
        <option value="off">停止</option>
      </select></label>
      <button class="act" id="btnSimStart">启动</button>
      <button class="danger" id="btnSimStop">停止</button>
      <span class="pill">已发 <b id="simSent">0</b></span>
    </div>
    <div class="row">
      <label class="f">AP 状态<input id="pAp" value="5" size="4"></label>
      <label class="f">手扶状态<input id="pHands" value="0" size="4"></label>
      <label class="f">EPAS handsOnLevel<input id="pHolt" value="1" size="4"></label>
      <label class="f">扭矩 raw<input id="pTorque" value="2050" size="7"></label>
      <label class="f">车速 kph<input id="pSpeed" value="0" size="6"></label>
      <label class="f">挡位<input id="pGear" value="4" size="3"></label>
      <button class="ghost" id="btnSimApply">应用参数</button>
    </div>
    <div class="mut" style="margin-top:6px">
      AP: 3=Autosteer 4=AP 5=NOA 6=FSD ｜ 扭矩 raw 2050=0Nm（1 LSB=0.01Nm）｜ 挡位 4=D
    </div>
  </div>
  <div class="card">
    <h2>发送的帧</h2>
    <div class="kv">
      <div class="k">A 0x399</div><div>DAS_status · AP 门 · 含计数器与 Tesla 校验</div>
      <div class="k">A 0x39B</div><div>DAS_status2 legacy · T2CAN TSL9 注入源</div>
      <div class="k">A 0x389</div><div>DAS_status2 · 限速</div>
      <div class="k">C 0x370</div><div>EPAS 扭矩 + handsOnLevel</div>
      <div class="k">C 0x257</div><div>DI_speed 车速</div>
      <div class="k">C 0x2B9 / 0x145</div><div>DAS_control / ESP_status</div>
      <div class="k">B 0x118 / 0x3E9 / 0x3F5 / 0x2E1</div><div>车身帧</div>
    </div>
  </div>
</section>

<!-- ========== 验收测试 ========== -->
<section id="tab-exp">
  <div class="card">
    <h2>验收判读 —— 把文档里的判据变成可执行清单</h2>
    <div class="row">
      <label class="f">场景<select id="expScene">
        <option value="off">未选择</option>
        <option value="ap">AP 门控（0x399 state 3..6）</option>
        <option value="r79">R79（0x3FD mux1 模板 + 回发）</option>
        <option value="tlssc">TLSSC（0x331 d0 低6位=0x1B）</option>
        <option value="lighting">灯光四项（手势 + 出口帧）</option>
        <option value="blink">Auto Blinker（0x24A 行为位）</option>
        <option value="all">全部</option>
      </select></label>
      <button class="act" id="btnExpStart">开始判读</button>
      <button class="ghost" id="btnExpReset">重新计时</button>
      <button class="ghost" id="btnExpRefresh">立即刷新</button>
      <span class="pill" id="pExpVerdict">判定 <b id="hExpVerdict">-</b></span>
      <span class="pill" id="pExpTime">已观察 <b id="hExpTime">0</b></span>
      <label class="i" style="margin-left:auto"><input type="checkbox" id="cbExpAuto" checked> 自动刷新</label>
    </div>
    <div class="mut" style="margin-top:4px" id="expDesc">选一个场景后点「开始判读」：引擎被动观察总线，不发任何帧。</div>
  </div>

  <div class="card">
    <h2>判读明细</h2>
    <div class="log" style="height:auto;max-height:300px"><table>
      <thead><tr>
        <th style="width:78px">判定</th><th style="width:34px">路</th><th style="width:58px">ID</th>
        <th style="width:64px">类型</th><th>项目</th><th style="width:120px">实测</th><th style="width:56px">必需</th>
      </tr></thead>
      <tbody id="tbExp"></tbody>
    </table></div>
    <pre id="expHint" style="margin-top:8px;display:none"></pre>
  </div>

  <div class="card">
    <h2>一键跑完整流程（示例）</h2>
    <div class="row">
      <button class="ghost" id="btnExpDemo">① 开 P4CAN 模拟 + 开 AP 判读</button>
      <button class="ghost" id="btnExpDemoLight">② 切灯光判读 + 触发爆闪</button>
      <button class="ghost" id="btnExpDemoStop">停止模拟</button>
    </div>
    <div class="mut" style="margin-top:4px">
      顺序：先把 P4 车型设成标准 3/Y 拓扑，接好三根线，再点 ①。
      判读 PASS 表示这条因果链通了（帧到位 + 载荷位对），不代表车上功能一定生效。
    </div>
  </div>
</section>

<!-- ========== 周期发送 ========== -->
<section id="tab-cyc">
  <div class="card">
    <h2>新增周期帧</h2>
    <div class="row">
      <label class="f">总线<select id="cyBus"><option>A</option><option>B</option><option>C</option></select></label>
      <label class="f">ID (HEX)<input id="cyId" value="39B" size="7"></label>
      <label class="f">DLC<input id="cyDlc" value="8" size="3"></label>
      <label class="f">数据 (HEX)<input id="cyData" value="05 00 00 00 00 A0 10 00" size="26"></label>
      <label class="f">周期 ms<input id="cyPeriod" value="20" size="5"></label>
      <button class="act" id="btnCyAdd">添加</button>
      <button class="ghost" id="btnCyOn">全部启用</button>
      <button class="ghost" id="btnCyOff">全部暂停</button>
      <button class="danger" id="btnCyClr">清空</button>
    </div>
  </div>
  <div class="card">
    <h2>周期帧表</h2>
    <table><thead><tr><th>#</th><th>总线</th><th>ID</th><th>周期</th><th>DLC</th><th>状态</th><th>已发</th><th>失败</th><th>操作</th></tr></thead>
    <tbody id="cyTb"></tbody></table>
  </div>
</section>

<!-- ========== 网关 ========== -->
<section id="tab-gw">
  <div class="card">
    <h2>新增转发规则</h2>
    <div class="row">
      <label class="f">源<select id="gwFrom"><option>A</option><option>B</option><option>C</option></select></label>
      <label class="f">目标<select id="gwTo"><option>B</option><option>A</option><option>C</option></select></label>
      <label class="f">ID 列表（逗号或空=全部）<input id="gwIds" size="26" placeholder="留空表示全部"></label>
      <button class="act" id="btnGwAdd">添加</button>
      <button class="danger" id="btnGwClr">清空</button>
    </div>
  </div>
  <div class="card">
    <h2>规则表</h2>
    <table><thead><tr><th>#</th><th>源</th><th>目标</th><th>范围</th><th>已转发</th><th>操作</th></tr></thead>
    <tbody id="gwTb"></tbody></table>
  </div>
</section>

<!-- ========== 诊断 ========== -->
<section id="tab-diag">
  <div class="card">
    <h2>物理层探测</h2>
    <div class="row">
      <label class="f">总线<select id="diagBus"><option>A</option><option>B</option><option>C</option></select></label>
      <label class="f">静听 ms<input id="diagMs" value="2500" size="6"></label>
      <button class="act" id="btnProbe">开始探测</button>
      <button class="ghost" id="btnAutobaud">自动波特率</button>
    </div>
    <pre id="probeOut" style="margin-top:8px">未运行</pre>
  </div>
  <div class="card">
    <h2>3CAN 台架自检（回环 → 三路隔离 → 流量 → 物理层）</h2>
    <div class="row">
      <label class="f">秒数<input id="benchSec" value="20" size="5"></label>
      <label class="f">模拟档<select id="benchProf">
        <option value="3can">3CAN</option><option value="t2can">T2CAN</option>
        <option value="p4can">P4CAN</option><option value="off">不灌流量</option>
      </select></label>
      <button class="act" id="btnBench">开始自检</button>
      <button class="ghost" id="btnLoopA">回环 A</button>
      <button class="ghost" id="btnLoopB">回环 B</button>
      <button class="ghost" id="btnLoopC">回环 C</button>
      <span class="mut" id="benchMsg"></span>
    </div>
    <pre id="benchOut" style="margin-top:8px">未运行</pre>
  </div>
  <div class="card">
    <h2>寄存器 / 状态</h2>
    <pre id="regOut">-</pre>
  </div>
</section>

<!-- ========== 配置 ========== -->
<section id="tab-conf">
  <div class="card">
    <h2>总线配置</h2>
    <div class="row">
      <label class="f">总线<select id="cfBus"><option>A</option><option>B</option><option>C</option></select></label>
      <label class="f">波特率<select id="cfBr">
        <option value="500000">500k</option><option value="250000">250k</option>
        <option value="125000">125k</option><option value="1000000">1M</option>
        <option value="100000">100k</option><option value="50000">50k</option></select></label>
      <label class="f">模式<select id="cfMode">
        <option value="normal">normal</option><option value="listen">listen-only</option>
        <option value="loopback">loopback</option><option value="oneshot">one-shot</option></select></label>
      <button class="act" id="btnCfApply">应用</button>
      <span class="mut" id="cfMsg"></span>
    </div>
  </div>
  <div class="card">
    <h2>通道开关（拓扑）</h2>
    <div class="mut" style="margin-bottom:8px">
      3CAN：A = 板载 MCP2515（CHASSIS），B = 新购 MCP2515 模块（BODY/VEH），
      C = 原生 TWAI + 外接收发器（PARTY）。关掉某路后该路不采集也不发送。
    </div>
    <div class="row" id="busSw">
      <label class="i"><input type="checkbox" id="swA" checked onchange="busTog('A',this.checked)"> BUS A（MCP2515 #1 · CHASSIS）</label>
      <label class="i"><input type="checkbox" id="swB" checked onchange="busTog('B',this.checked)"> BUS B（MCP2515 #2 · BODY/VEH）</label>
      <label class="i"><input type="checkbox" id="swC" checked onchange="busTog('C',this.checked)"> BUS C（TWAI · PARTY）</label>
    </div>
    <div class="row">
      <button class="ghost" id="btnBusUp">三路重建</button>
      <label class="f">B 路晶振<select id="xtalHz">
        <option value="8000000">8 MHz</option>
        <option value="16000000">16 MHz</option>
        <option value="12000000">12 MHz</option></select></label>
      <button class="ghost" id="btnXtal">应用晶振</button>
      <span class="mut" id="busSwMsg"></span>
    </div>
  </div>
  <div class="card">
    <h2>串口命令控制台</h2>
    <div class="row">
      <input id="cmdIn" style="flex:1" placeholder="!PING / !STAT / !TX,A,399,8,0500000000A0009F">
      <button class="act" id="btnCmd">发送</button>
    </div>
    <pre id="cmdOut" style="margin-top:8px">-</pre>
    <div class="mut">串口命令同样作用于 HTTP 控制；此框通过 /api/ 等价接口执行。</div>
  </div>
  <div class="card">
    <h2>维护</h2>
    <div class="row">
      <button class="ghost" id="btnClearAll">清空统计与缓存</button>
      <button class="danger" id="btnReset">软复位</button>
      <label class="i"><input type="checkbox" id="cbStream" checked> 串口帧流</label>
    </div>
  </div>
</section>
</main>

<script>
var lastSeq=0, paused=false, rows=[], stats={}, idAuto=true, selId=null;
function $(i){return document.getElementById(i);}
function api(p,body){return fetch(p,{method:body?'POST':'GET',headers:{'Content-Type':'application/json'},body:body?JSON.stringify(body):undefined}).then(function(r){return r.json();});}
function hx(n,w){var s=(n>>>0).toString(16).toUpperCase();while(s.length<w)s='0'+s;return s;}
function d2(n){return n<10?'0'+n:''+n;}

/* 标签切换 */
var tabs=document.querySelectorAll('nav button');
for(var i=0;i<tabs.length;i++){tabs[i].onclick=function(){
  for(var k=0;k<tabs.length;k++)tabs[k].className='';
  this.className='on';
  var ss=document.querySelectorAll('section');
  for(var k=0;k<ss.length;k++)ss[k].className='';
  $('tab-'+this.dataset.t).className='on';
  if(this.dataset.t==='ids')refreshIds();
};}

/* 信号解码表（与 pc/decoder.py 保持一致） */
var SIG=[
 {bus:'A',id:0x399,name:'DAS_status',sig:[
   ['AP状态',0,4,1,0,''],['手扶',42,4,1,0,''],['计数器',52,4,1,0,''],['校验',56,8,1,0,'']]},
 {bus:'A',id:0x39B,name:'DAS_status2(L)',sig:[
   ['AP状态',0,4,1,0,''],['手扶',42,4,1,0,''],['计数器',52,4,1,0,''],['校验',56,8,1,0,'']]},
 {bus:'A',id:0x389,name:'DAS_status2',sig:[
   ['限速mph',0,9,0.4,0,''],['计数器',52,4,1,0,''],['校验',56,8,1,0,'']]},
 {bus:'A',id:0x370,name:'EPAS3S_sysStatus',sig:[
   ['扭矩Nm',19,12,0.01,-20.5,''],['handsOnLevel',38,2,1,0,''],['计数器',48,4,1,0,''],['校验',56,8,1,0,'']]},
 {bus:'B',id:0x370,name:'SCS_alertMatrix2',sig:[['计数器',48,4,1,0,'']]},
 {bus:'C',id:0x370,name:'EPAS3P_sysStatus',sig:[
   ['扭矩Nm',19,12,0.01,-20.5,''],['handsOnLevel',38,2,1,0,''],['计数器',48,4,1,0,''],['校验',56,8,1,0,'']]},
 {bus:'C',id:0x257,name:'DI_speed',sig:[
   ['uiSpeed',24,9,1,0,'kph'],['vehSpeed',43,13,0.08,-40,'kph'],['计数器',8,4,1,0,''],['校验',0,8,1,0,'']]},
 {bus:'C',id:0x2B9,name:'DAS_control',sig:[
   ['设定速度',0,12,0.1,0,'kph'],['ACC状态',12,4,1,0,''],['计数器',53,3,1,0,'']]},
 {bus:'C',id:0x145,name:'ESP_status',sig:[['espMode',12,2,1,0,''],['计数器',8,4,1,0,'']]},
 {bus:'B',id:0x118,name:'DI_systemStatus',sig:[
   ['systemState',16,3,1,0,''],['挡位',21,3,1,0,''],['油门%',32,8,0.4,0,'%'],['计数器',8,4,1,0,'']]},
 {bus:'B',id:0x3E9,name:'DAS_bodyControls',sig:[['转向灯',8,3,1,0,''],['计数器',52,4,1,0,'']]},
 {bus:'B',id:0x3F5,name:'VCFRONT_lighting',sig:[['左灯',0,2,1,0,''],['右灯',2,2,1,0,'']]}
];
function sigFor(bus,id){
  for(var i=0;i<SIG.length;i++) if(SIG[i].id===id && SIG[i].bus===bus) return SIG[i];
  return null;
}
function bitLE(d,start,len){
  var v=0;
  for(var i=0;i<len;i++){var b=start+i;if((d[b>>3]>>(b&7))&1)v|=(1<<i);}
  return v>>>0;
}
function decode(bus,id,d,dlc){
  var s=sigFor(bus,id); if(!s) return '';
  var out=[];
  for(var i=0;i<s.sig.length;i++){
    var n=s.sig[i][0],st=s.sig[i][1],ln=s.sig[i][2],sc=s.sig[i][3],of=s.sig[i][4],u=s.sig[i][5];
    if((st+ln)>dlc*8 && n!=='校验') continue;
    var raw=bitLE(d,st,ln);
    var val=raw*sc+of;
    if(n.indexOf('校验')===0) out.push(n+'='+hx(raw,2));
    else out.push(n+'='+(Math.abs(val)>=100?val.toFixed(0):val.toFixed(2))+u);
  }
  return out.join(' ');
}
function teslaChk(id,d){var s=(id>>8)+(id&0xFF);for(var i=0;i<7;i++)s+=d[i];return s&0xFF;}

/* 状态 */
function renderStatus(d){
  if(!d)return; stats=d;
  var byBus={};
  for(var i=0;i<(d.buses||[]).length;i++) byBus[d.buses[i].bus]=d.buses[i];
  function set(id,v){var e=$(id);if(e)e.textContent=v;}
  function pill(id,ok,txt){var e=$(id);if(!e)return;e.className='pill'+(ok?'':' bad');}
  var a=byBus.A||{},b=byBus.B||{},c=byBus.C||{};
  pill('pBusA',a.ok,a.bus);pill('pBusB',b.ok,b.bus);pill('pBusC',c.ok,c.bus);
  function mark(id,o){
    var e=$(id); if(!e)return;
    e.className='pill'+(o.garbage?' warn':(o.ok?'':' bad'));
    e.innerHTML=o.bus+' <b>'+(o.garbage?'隔离':(o.ok?o.bitrate/1000+'k':'离线'))+'</b>';
  }
  mark('pBusA',a);mark('pBusB',b);mark('pBusC',c);
  set('hA',a.ok?a.bitrate/1000+'k':'离线');set('hB',b.ok?b.bitrate/1000+'k':'离线');set('hC',c.ok?c.bitrate/1000+'k':'离线');
  set('sRxA',a.rxRate||0);set('sTxA',a.txRate||0);
  set('sRxB',b.rxRate||0);set('sTxB',b.txRate||0);
  set('sRxC',c.rxRate||0);set('sTxC',c.txRate||0);
  var ea=$('sErrA'); if(ea) ea.innerHTML=(a.tec||0)+'<small>/'+(a.rec||0)+'</small>';
  var ec=$('sErrC'); if(ec) ec.innerHTML=(c.tec||0)+'<small>/'+(c.rec||0)+'</small>';
  $('cErrA').className='stat'+((a.tec>95||a.rec>95)?' bad':'ok');
  $('cErrC').className='stat'+((c.tec>95||c.rec>95)?' bad':'ok');
  set('sLdA',(a.load||0)/10);set('sLdC',(c.load||0)/10);
  var r=$('sLdA'); if(r) r.innerHTML=((a.load||0)/10).toFixed(1)+'<small>%</small>';
  var r2=$('sLdC'); if(r2) r2.innerHTML=((c.load||0)/10).toFixed(1)+'<small>%</small>';
  set('sRing',d.seq||0);set('sDrop',d.ring_dropped||0);
  set('hHeap',Math.round((d.free_heap||0)/1024)+'K');
  set('hTopo',(d.mcp_count||'?')+'xMCP / '+(d.active_buses||0)+'路');
  var swA=$('swA'),swB=$('swB'),swC=$('swC');
  if(swA)swA.checked=!!a.enabled; if(swB)swB.checked=!!b.enabled; if(swC)swC.checked=!!c.enabled;
  set('hUp',Math.round((d.uptime_ms||0)/1000)+'s');
  var sim=d.sim||{};
  set('hSim',sim.running?(sim.profile+' 运行'):'停');
  $('pSim').className='pill'+(sim.running?'':' ');
  set('simSent',sim.sent||0);
  renderCyclic(d.cyclic||[]);
  renderGw(d.gw||[]);
  function busLine(n,o){
    var ref=(o.ref_hz||0)? (o.ref_hz/1e6).toFixed(0)+'MHz':'-';
    return n+': '+(o.drv||'-')+' '+(o.present?'在位':'缺片')+
      '  ref='+ref+'  br='+((o.bitrate||0)/1000)+'k  TEC='+(o.tec||0)+
      ' REC='+(o.rec||0)+' mode='+(o.mode||'-')+' rx='+(o.rx||0)+
      ' tx='+(o.tx||0)+' fail='+(o.txFail||0)+
      (o.busOff?' busoff='+o.busOff:'')+
      (o.rxNoise?' noise='+o.rxNoise:'')+((o.one_shot)?' 1shot':' retry')+'\n';
  }
  $('regOut').textContent=
    busLine('A',a)+busLine('B',b)+busLine('C',c)+
    '拓扑: '+(d.can_mode||'?')+'  active='+(d.active_buses||0)+
    ' present='+(d.present_buses||0)+'  triple_ready='+(d.triple_ready?'yes':'no')+'\n'+
    'loop max='+((d.loop_max_us||0)/1000).toFixed(2)+'ms  heap='+d.free_heap+'  min='+d.min_heap;
}

/* 报文表 */
function pushFrames(arr){
  if(!arr||!arr.length)return;
  var tb=$('tb'),frag='';
  for(var i=0;i<arr.length;i++){
    var f=arr[i];
    if(f.seq<=lastSeq)continue;
    lastSeq=f.seq;
    if(!$('cb'+f.bus).checked) continue;
    if(!$('cbTx').checked && f.tx) continue;
    var flt=$('flt').value.trim().toUpperCase();
    var idh=hx(f.id,3);
    if(flt && idh.indexOf(flt.replace('*',''))!==0) continue;
    var data=f.data.map(function(x){return hx(x,2);}).join(' ');
    var dec=decode(f.bus,f.id,f.data,f.dlc);
    if(f.dlc>=8){
      var pad=f.data.concat([0,0,0,0,0,0,0,0]).slice(0,8);
      var chk=teslaChk(f.id,pad);
      dec+=(chk===pad[7])?' <span class="ok">chk</span>':' <span class="bad">chk!</span>';
    }
    frag+='<tr class="'+(f.tx?'tx':'rx')+'"><td>'+(f.t/1000).toFixed(3)+'</td><td>'+(f.tx?'TX':'RX')+'</td><td>'+f.bus+'</td><td>0x'+idh+'</td><td>'+f.dlc+'</td><td>'+data+'</td><td class="mut">'+dec+'</td></tr>';
  }
  if(frag){
    tb.insertAdjacentHTML('beforeend',frag);
    while(tb.rows.length>800)tb.deleteRow(0);
    if($('cbAuto').checked)$('log').scrollTop=$('log').scrollHeight;
  }
  $('logInfo').textContent='共 '+tb.rows.length+' 条';
}

/* 周期表 */
function renderCyclic(list){
  var tb=$('cyTb'),s='';
  for(var i=0;i<list.length;i++){
    var e=list[i];
    s+='<tr><td>'+e.idx+'</td><td>'+e.bus+'</td><td>0x'+hx(e.id,3)+'</td><td>'+e.period+'ms</td><td>'+e.dlc+'</td>'+
       '<td>'+(e.enabled?'<span class="ok">启用</span>':'<span class="mut">暂停</span>')+'</td><td>'+e.sent+'</td><td>'+e.fail+'</td>'+
       '<td><button class="ghost" onclick="cyTog('+e.idx+','+(e.enabled?0:1)+')">'+(e.enabled?'暂停':'启用')+'</button> '+
       '<button class="danger" onclick="cyDel('+e.idx+')">删</button></td></tr>';
  }
  tb.innerHTML=s;
}
function cyTog(i,on){api('/api/cyclic',{act:on?'on':'off',idx:i}).then(poll);}
function cyDel(i){api('/api/cyclic',{act:'del',idx:i}).then(poll);}

/* 网关表 */
function renderGw(list){
  var tb=$('gwTb'),s='';
  for(var i=0;i<list.length;i++){
    var e=list[i];
    s+='<tr><td>'+e.idx+'</td><td>'+e.from+'</td><td>'+e.to+'</td><td>'+(e.all?'全部':(e.count+' 个 ID'))+'</td><td>'+e.forwarded+'</td>'+
       '<td><button class="danger" onclick="gwDel('+e.idx+')">删</button></td></tr>';
  }
  tb.innerHTML=s;
}
function gwDel(i){api('/api/gateway',{act:'del',idx:i}).then(poll);}

/* ID 汇总 */
function refreshIds(){
  api('/api/ids').then(function(list){
    var tb=$('idTb'),rows=[];
    for(var i=0;i<list.length;i++){
      var e=list[i];
      rows.push({bus:e.bus,id:e.id,count:e.count,period:e.period,jitter:e.jitter,dlc:e.dlc,tx:e.tx,
                 data:(e.data||[]).map(function(x){return hx(x,2);}).join(' ')});
    }
    rows.sort(function(x,y){return y.count-x.count;});
    var s='';
    for(var i=0;i<rows.length;i++){
      var r=rows[i];
      s+='<tr><td>'+r.bus+'</td><td>0x'+hx(r.id,3)+'</td><td>'+r.count+'</td><td>'+r.period+'</td><td>'+r.jitter+'</td><td>'+r.dlc+'</td><td>'+r.tx+'</td><td class="mut">'+r.data+'</td></tr>';
    }
    tb.innerHTML=s;
    $('idInfo').textContent=rows.length+' 个 ID';
  });
}

/* 轮询 */
function poll(){
  api('/api/status').then(renderStatus).catch(function(){});
  if(!paused){
    api('/api/frames?since='+lastSeq+'&limit=256').then(pushFrames).catch(function(){});
  }
}

/* 事件绑定 */
$('btnPause').onclick=function(){paused=!paused;this.textContent=paused?'继续':'暂停';};
$('btnClear').onclick=function(){$('tb').innerHTML='';lastSeq=0;api('/api/clear',{}).then(poll);};
$('btnCsv').onclick=function(){
  var csv='t_ms,bus,dir,id,dlc,data\n';
  var tr=$('tb').rows;
  for(var i=0;i<tr.length;i++){
    var c=tr[i].cells;
    csv+=c[0].textContent+','+c[2].textContent+','+c[1].textContent+','+c[3].textContent+','+c[4].textContent+',"'+c[5].textContent+'"\n';
  }
  var a=document.createElement('a');
  a.href=URL.createObjectURL(new Blob([csv],{type:'text/csv'}));
  a.download='c3can_'+Date.now()+'.csv';a.click();
};
$('btnSend').onclick=function(){
  var bus=$('txBus').value;
  var id=parseInt($('txId').value,16)||0;
  var dlc=+$('txDlc').value||8;
  var arr=$('txData').value.trim().split(/[\s,:]+/).map(function(x){return parseInt(x,16)||0;});
  api('/api/tx',{bus:bus,id:id,dlc:dlc,data:arr,ext:$('txExt').checked}).then(function(r){
    $('sendMsg').innerHTML=r.ok?'<span class="ok">已发送</span>':'<span class="bad">失败</span>';
  });
};
$('btnSimStart').onclick=function(){api('/api/sim',{profile:$('simProfile').value}).then(poll);};
$('btnSimStop').onclick=function(){api('/api/sim',{profile:'off'}).then(poll);};
$('btnSimApply').onclick=function(){
  api('/api/sim',{ap:+$('pAp').value,hands:+$('pHands').value,holt:+$('pHolt').value,
                  torque:+$('pTorque').value,speed:+$('pSpeed').value,gear:+$('pGear').value}).then(poll);
};
/* ===== 验收判读 ===== */
var expAuto=true, expTimer=null;
function expStatusClass(s){return s==='PASS'?'ok':(s==='FAIL'?'bad':(s==='PENDING'?'warn':''));}
function renderExp(d){
  if(!d)return;
  $('expDesc').textContent=d.desc||'—';
  var v=d.ok?'PASS':(d.fail?'FAIL':(d.pending?'PENDING':'—'));
  $('hExpVerdict').textContent=v;
  $('pExpVerdict').className='pill'+(d.ok?' ': (d.fail?' bad':' warn'));
  $('hExpTime').textContent=Math.round((d.elapsedMs||0)/1000)+' s';
  var tb=$('tbExp'); tb.innerHTML='';
  var hints=[];
  for(var i=0;i<(d.items||[]).length;i++){
    var it=d.items[i];
    var tr=document.createElement('tr');
    var cls=expStatusClass(it.status);
    var meas='—';
    if(it.kind==='RATE') meas=(it.measured||0)+' Hz / 需'+it.minHz;
    else if(it.kind==='BIT') meas=(it.measured===undefined?'—':('实'+it.measured+' 期'+it.want));
    else meas=(it.seen||0)+' 帧';
    tr.innerHTML='<td class="'+cls+'">'+it.status+'</td><td>'+it.bus+'</td><td>'+it.id+
      '</td><td class="mut">'+it.kind+'</td><td>'+it.label+'</td><td class="mut">'+meas+
      '</td><td class="mut">'+(it.required?'是':'可选')+'</td>';
    tb.appendChild(tr);
    if(it.status==='FAIL'&&it.hint) hints.push('['+it.bus+' '+it.id+' '+it.label+'] '+it.hint);
  }
  var hp=$('expHint');
  if(hints.length){hp.style.display='block';hp.textContent='修复方向：\n'+hints.join('\n');}
  else hp.style.display='none';
}
function fetchExp(){
  api('/api/expect').then(renderExp).catch(function(){});
}
$('btnExpStart').onclick=function(){
  var sc=$('expScene').value;
  api('/api/expect?scene='+encodeURIComponent(sc)).then(function(d){
    renderExp(d);
    if(expAuto&&!expTimer) expTimer=setInterval(fetchExp,1000);
  });
};
$('btnExpReset').onclick=function(){
  api('/api/expect?reset=1').then(renderExp);
};
$('btnExpRefresh').onclick=fetchExp;
$('cbExpAuto').onchange=function(){
  expAuto=this.checked;
  if(!expAuto&&expTimer){clearInterval(expTimer);expTimer=null;}
  else if(expAuto&&!expTimer) expTimer=setInterval(fetchExp,1000);
};
$('btnExpDemo').onclick=function(){
  api('/api/sim',{profile:'p4can',ap:5,speed:60,gear:4}).then(function(){
    return api('/api/expect?scene=ap');
  }).then(function(d){
    renderExp(d);
    if(expAuto&&!expTimer) expTimer=setInterval(fetchExp,1000);
    poll();
  });
};
$('btnExpDemoLight').onclick=function(){
  api('/api/expect?scene=lighting').then(function(d){
    renderExp(d);
    if(expAuto&&!expTimer) expTimer=setInterval(fetchExp,1000);
    return api('/api/sim',{light:'strobe'});
  }).then(poll);
};
$('btnExpDemoStop').onclick=function(){api('/api/sim',{profile:'off'}).then(poll);};

$('btnCyAdd').onclick=function(){
  var arr=$('cyData').value.trim().split(/[\s,:]+/).map(function(x){return parseInt(x,16)||0;});
  api('/api/cyclic',{act:'add',bus:$('cyBus').value,id:parseInt($('cyId').value,16)||0,
    dlc:+$('cyDlc').value,data:arr,period:+$('cyPeriod').value}).then(poll);
};
$('btnCyOn').onclick=function(){api('/api/cyclic',{act:'on'}).then(poll);};
$('btnCyOff').onclick=function(){api('/api/cyclic',{act:'off'}).then(poll);};
$('btnCyClr').onclick=function(){api('/api/cyclic',{act:'clr'}).then(poll);};
$('btnGwAdd').onclick=function(){
  var raw=$('gwIds').value.trim();
  var ids=raw?raw.split(/[\s,:]+/).map(function(x){return parseInt(x,16)||0;}):null;
  var body={act:'add',from:$('gwFrom').value,to:$('gwTo').value};
  if(ids) body.ids=ids;
  api('/api/gateway',body).then(poll);
};
$('btnGwClr').onclick=function(){api('/api/gateway',{act:'clr'}).then(poll);};
$('btnProbe').onclick=function(){
  $('probeOut').textContent='探测中...';
  api('/api/probe',{bus:$('diagBus').value,ms:+$('diagMs').value}).then(function(r){$('probeOut').textContent=r.text;});
};
$('btnAutobaud').onclick=function(){
  $('probeOut').textContent='扫描中（约 3 秒）...';
  api('/api/autobaud',{bus:$('diagBus').value}).then(function(r){$('probeOut').textContent=r.text;});
};
$('btnBench').onclick=function(){
  var sec=+$('benchSec').value||20;
  $('benchMsg').textContent='运行中（约 '+sec+' 秒），请等待...';
  $('benchOut').textContent='采集中...';
  api('/api/bench',{sec:sec,profile:$('benchProf').value}).then(function(r){
    $('benchOut').textContent=r.text;
    $('benchMsg').textContent='完成 · '+(r.level||'')+' · '+r.active_buses+' 路 · 串线 '+(r.crosstalk||0);
    poll();
  });
};
function loopBus(b){
  $('benchMsg').textContent='回环 BUS '+b+' ...';
  api('/api/loop',{bus:b}).then(function(r){
    $('benchOut').textContent=r.text;
    $('benchMsg').textContent='BUS '+b+' 回环'+(r.ok?'通过':'未通过');
    poll();
  });
}
$('btnLoopA').onclick=function(){loopBus('A');};
$('btnLoopB').onclick=function(){loopBus('B');};
$('btnLoopC').onclick=function(){loopBus('C');};
$('btnBusUp').onclick=function(){
  api('/api/busup',{bitrate:500000}).then(function(r){
    $('busSwMsg').textContent='已重建 '+r.active+' 路 @'+r.bitrate;
    poll();
  });
};
$('btnXtal').onclick=function(){
  api('/api/xtal',{bus:'B',hz:+$('xtalHz').value}).then(function(r){
    $('busSwMsg').textContent='BUS '+r.bus+' 晶振 → '+(r.now/1e6)+' MHz';
    poll();
  });
};
$('btnCfApply').onclick=function(){
  api('/api/bus',{bus:$('cfBus').value,bitrate:+$('cfBr').value,mode:$('cfMode').value}).then(function(r){
    $('cfMsg').innerHTML=r.ok?'<span class="ok">已应用</span>':'<span class="bad">失败</span>';
    poll();
  });
};
$('btnClearAll').onclick=function(){api('/api/clear',{}).then(poll);};
$('btnReset').onclick=function(){if(confirm('软复位设备？'))api('/api/reset',{});};
$('cbStream').onchange=function(){
  // 该开关只影响串口输出，通过命令通道下发
};
$('btnCmd').onclick=function(){
  var c=$('cmdIn').value.trim();
  if(!c)return;
  var out=$('cmdOut');
  // 把 ! 命令翻译成对应 API
  var m=c.split(',');
  var name=m[0].toUpperCase();
  var p=null;
  if(name==='!PING'||name==='!STAT') p=api('/api/status');
  else if(name==='!CLEAR') p=api('/api/clear',{});
  else if(name==='!RESET') p=api('/api/reset',{});
  else if(name==='!SIM') p=api('/api/sim',{profile:(m[1]||'off')});
  else if(name==='!TX') p=api('/api/tx',{bus:m[1],id:parseInt(m[2],16),dlc:+m[3],
        data:(m[4]||'').match(/.{1,2}/g)?(m[4]||'').match(/.{1,2}/g).map(function(x){return parseInt(x,16);}):[]});
  else if(name==='!SPEED') p=api('/api/bus',{bus:m[1],bitrate:+m[2]});
  else if(name==='!MODE') p=api('/api/bus',{bus:m[1],mode:m[2]});
  else if(name==='!PROBE') p=api('/api/probe',{bus:m[1],ms:+(m[2]||2500)});
  else if(name==='!BENCH') p=api('/api/bench',{sec:+(m[1]||20),profile:m[2]||'t2can'});
  else p=Promise.resolve({err:'该命令请用串口发送'});
  p.then(function(r){out.textContent=JSON.stringify(r,null,1);});
};

function busTog(b,on){
  api('/api/bus',{bus:b,enabled:on}).then(function(r){
    $('busSwMsg').textContent='BUS '+b+(on?' 已启用':' 已关闭')+(r.hw===false&&on?'（硬件未响应）':'');
    poll();
  });
}
setInterval(poll,500);
setInterval(function(){ if(idAuto && $('tab-ids').className==='on') refreshIds(); },1000);
$('cbIdAuto').onchange=function(){idAuto=this.checked;};
poll();
</script></body></html>)HTMLPAGE";