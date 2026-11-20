R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>晨昏线 · 本地连接</title>
<style>
:root{color-scheme:light;--paper:#f5f2ea;--card:#fffdf8;--ink:#232721;--muted:#545b51;--line:#dedbd1;--accent:#264c3a;--sage:#e5ede6}
*{box-sizing:border-box}body{margin:0;background:var(--paper);color:var(--ink);font:15px/1.55 system-ui,"PingFang SC","Microsoft YaHei",sans-serif}
main{width:min(960px,100%);padding:36px 26px 30px;margin:auto}
h1,h2,h3,p{margin:0}h1{font-size:clamp(26px,5vw,40px);font-weight:680;letter-spacing:-.045em}
h2{font-size:22px;letter-spacing:-.035em}h3{font-size:16px}.muted,small{color:var(--muted)}small{display:block;margin-top:8px}
header{display:flex;justify-content:space-between;align-items:center;gap:14px;margin-bottom:24px}
.brand{color:var(--accent);font-size:13px;font-weight:720;letter-spacing:.12em}.connection{text-align:right;color:var(--muted);font-size:13px}
.pill{display:inline-block;padding:4px 10px;border-radius:20px;background:var(--sage);color:var(--accent);font-weight:690;margin-bottom:3px}
nav{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:6px;padding:5px;background:#e9e6dc;border-radius:14px;margin-bottom:22px}
button,input,select,textarea{font:inherit;color:inherit}button,input[type=file],input[type=checkbox],select{cursor:pointer}
button{background:var(--accent);color:white;border:1px solid transparent;border-radius:9px;min-height:42px;padding:8px 14px;font-weight:660}
button.secondary{background:var(--card);color:var(--accent);border-color:var(--line)}
button:disabled{opacity:.54;cursor:default}button:hover:not(:disabled){filter:brightness(.94)}
nav button{background:transparent;color:var(--muted);padding-inline:4px;white-space:nowrap}
nav button[aria-selected=true]{background:var(--card);color:var(--accent);box-shadow:0 1px 4px #39332a18}
input:not([type=checkbox]),select,textarea{display:block;width:100%;min-width:0;padding:8px 10px;background:var(--card);border:1px solid #babbb0;border-radius:8px}
input[type=checkbox]{accent-color:var(--accent);width:17px;height:17px;margin:0}
input[type=file]{font-size:13px}input[type=file]::file-selector-button{border:0;border-radius:5px;background:var(--sage);color:var(--accent);padding:6px 9px;margin-right:8px}
textarea{resize:vertical}button:focus-visible,input:focus-visible,select:focus-visible,textarea:focus-visible,summary:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.card,.status{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:19px}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:14px}.stack{display:grid;gap:14px;align-content:start}
.transfer-area form,.wifi-form{display:grid;gap:12px;margin-top:13px}.wifi-form{max-width:430px}
label.field{display:grid;gap:4px;color:var(--muted);font-size:13px}.dest{display:grid;gap:6px;font-size:13px;color:var(--muted)}
.check{display:inline-flex;align-items:center;gap:7px;min-height:30px}.actions{display:flex;flex-wrap:wrap;align-items:center;gap:8px}
.panel-title{display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap;margin-bottom:12px}
.subnav{display:flex;flex-wrap:wrap;gap:6px;margin-bottom:12px}.subnav button{padding-inline:11px}
.subnav button[aria-pressed=true]{background:var(--sage);border-color:#acbfae;color:var(--accent)}.feedback{min-height:1.5em;color:var(--accent);overflow-wrap:anywhere}
.error{color:#8c3627}
.preview{padding:16px;background:#e8e6dd;border-radius:14px;display:grid;justify-items:center;gap:8px}
.preview .row-title{width:100%}.preview canvas{display:block;width:100%;max-width:360px;height:auto;background:white;box-shadow:0 2px 13px #2a26202b}
.new-layer-card{display:flex;gap:10px;justify-content:space-between;align-items:center}
.layer-list{display:grid;gap:7px}.layer-item{border:1px solid var(--line);background:var(--card);border-radius:10px}
.layer-header{display:flex;align-items:stretch;gap:6px;padding:3px}
.layer-title{flex:1;display:flex;align-items:center;justify-content:space-between;gap:8px;text-align:left;min-width:0}
.layer-title[aria-expanded=true]{background:var(--sage);border-color:#acbfae}
.layer-title small{margin:0;white-space:nowrap}.layer-edit{padding:8px 12px 12px}
.design-feedback:empty{display:none}
.layer-grip{width:42px;padding:4px;font-size:23px;line-height:1;touch-action:none;cursor:grab;user-select:none;-webkit-touch-callout:none}
.layer-grip:active{cursor:grabbing}.layer-item.dragging{opacity:.65}.layer-item.drop-target{outline:2px solid var(--accent);outline-offset:2px}
.layer-dialog{width:min(440px,calc(100% - 28px));max-height:calc(100% - 32px);border:1px solid var(--line);border-radius:15px;background:var(--card);color:var(--ink);padding:18px}
.layer-dialog::backdrop{background:#20282085}.layer-dialog .panel-title{margin-bottom:12px}
.layer-dialog .options{display:grid;gap:8px}.layer-dialog .options button{text-align:left}
.version{display:grid;gap:7px}.version label{font-weight:680}.version select{max-width:280px}
.fields{display:grid;grid-template-columns:1fr 1fr;gap:8px}.wide{grid-column:1 / -1}
.setting-controls{display:grid;gap:8px}.settings-grid{align-items:start}
.maintenance-row{display:flex;justify-content:space-between;align-items:center;gap:12px;padding-block:12px;border-top:1px solid var(--line)}
.maintenance-row small{margin-top:3px}.maintenance-row button{flex:none}.danger button{color:#8c3627}
#account-feedback:empty{display:none}
.editor-row,.alarm-row{padding:11px;border:1px solid var(--line);border-radius:10px;display:grid;gap:8px}
.row-title{display:flex;justify-content:space-between;align-items:center;gap:8px}.row-title button{min-height:32px;padding-block:3px}
.weekday{display:flex;flex-wrap:wrap;gap:6px 12px}
.segments{display:flex;height:18px;border-radius:7px;overflow:hidden;background:#e5e5dd;margin-top:10px}
.seg{position:relative;min-width:4px;background:#e8eae4;border-right:2px solid #fff}.seg:last-child{border-right:0}
.fill{height:100%;width:0;transition:width .12s linear}.fileline{margin-top:9px;font-weight:650;overflow-wrap:anywhere}
.legend{display:flex;flex-wrap:wrap;gap:7px;margin-top:8px}.tag{font-size:12px;padding:4px 7px;border-radius:6px;background:#f1f0e9;overflow-wrap:anywhere}
.result{white-space:pre-wrap;margin-top:8px}.downloads,.shot-list{display:flex;flex-direction:column;gap:9px;margin-top:10px}
.book{padding:11px;border:1px solid var(--line);border-radius:8px}summary{cursor:pointer;font-weight:680;overflow-wrap:anywhere}
.shot,a{color:var(--accent);overflow-wrap:anywhere}.empty,.shot-date{color:var(--muted)}.shot-date{margin-top:8px;font-weight:680}
footer{border-top:1px solid var(--line);margin-top:24px;padding-top:13px;display:flex;justify-content:space-between;gap:10px;font-size:13px;color:var(--muted)}
[hidden]{display:none!important}
@media(max-width:640px){main{padding:24px 14px}.grid{grid-template-columns:1fr}.card,.status{padding:15px}.preview canvas{max-width:245px}
nav{gap:3px}nav button{padding-inline:2px;font-size:clamp(11px,3.45vw,15px);white-space:normal;line-height:1.25}}
</style>
</head>
<body><main>
<header><div><div class="brand">晨昏线</div><h1>本地连接</h1></div>
<div class="connection"><span id="link-mode" class="pill">正在连接</span><div id="clock-status" aria-live="polite">正在读取设备时间…</div></div></header>
<nav role="tablist" aria-label="本地连接">
<button id="tab-wifi" role="tab" aria-selected="true" aria-controls="wifi">Wi-Fi 配置</button>
<button id="tab-books" role="tab" aria-selected="false" aria-controls="books">本地传书</button>
<button id="tab-design" role="tab" aria-selected="false" aria-controls="design">封面与闹钟</button>
<button id="tab-settings" role="tab" aria-selected="false" aria-controls="settings">设备设置</button>
</nav>
<section id="books" role="tabpanel" aria-labelledby="tab-books" class="stack transfer-area" hidden>
<div class="grid">
<section class="card"><h2>发送书籍</h2><small>TXT 或 EPUB，保存到「待看」。</small>
<form method="post" action="/upload/book" enctype="multipart/form-data">
<input aria-label="选择书籍" type="file" name="file" accept=".txt,.epub,text/plain,application/epub+zip" multiple required>
<button type="submit">发送所选书籍</button></form></section>
<section class="card"><h2>发送图片</h2><small>JPG、JPEG 或 PNG，保存到图库。</small>
<form method="post" action="/upload/image" enctype="multipart/form-data">
<label class="dest">图库文件夹<input type="text" name="folder" value="局域网上传" maxlength="300"></label>
<input aria-label="选择图片" type="file" name="file" accept=".jpg,.jpeg,.png,image/jpeg,image/png" multiple required>
<button type="submit">发送所选图片</button></form></section>
</div>
<section class="status"><b id="state" role="status">等待选择文件</b><div id="segments" class="segments"></div>
<div id="current" class="fileline"></div><div id="legend" class="legend"></div><div id="result" class="result"></div>
<button id="retry-uploads" class="secondary" type="button" hidden>只重试失败项</button></section>
<details id="screenshot-section" class="status"><summary>截图下载</summary><div id="shots" class="downloads"></div></details>
</section>
<section id="wifi" role="tabpanel" aria-labelledby="tab-wifi" class="card">
<div class="panel-title"><h2>连接 Wi-Fi</h2></div>
<p id="wifi-current" class="muted"></p>
<form id="wifi-form" class="wifi-form">
<label class="field">Wi-Fi 名称<input name="ssid" maxlength="32" required autocapitalize="off" spellcheck="false"></label>
<label class="field">密码<input name="password" type="password" maxlength="64" autocomplete="new-password"></label>
<p id="wifi-help" class="muted"></p>
<div class="actions"><button type="submit">连接并保存</button></div>
<p id="wifi-feedback" class="feedback" role="status"></p>
</form>
</section>
<section id="design" role="tabpanel" aria-labelledby="tab-design" hidden>
<div class="subnav" aria-label="设计类型">
<button class="secondary" data-design="boot" aria-pressed="true">开机封面</button>
<button class="secondary" data-design="alarm" aria-pressed="false">闹钟</button>
<button class="secondary" data-design="background" aria-pressed="false">闹钟背景</button>
</div>
<div id="design-content" class="stack"></div>
</section>
<section id="settings" role="tabpanel" aria-labelledby="tab-settings" class="stack" hidden>
<section class="card stack">
<div class="row-title"><h2>VP 账号</h2><button id="unbind-account" class="secondary" type="button" hidden>退出绑定</button></div>
<p id="account-status" role="status">正在读取绑定状态…</p>
<p id="account-hint" class="muted" hidden></p>
<p id="account-feedback" class="feedback" role="status"></p>
</section>
<div id="settings-content" class="grid settings-grid"></div>
</section>
<footer><span>Terminator</span></footer>
</main>
<script>
const state=document.getElementById('state'),segments=document.getElementById('segments'),
current=document.getElementById('current'),legend=document.getElementById('legend'),result=document.getElementById('result'),
colors=['#264c3a','#426783','#a45f45','#756184','#497b73','#9c533d','#65753c','#526395'];
)HTML"
#include "upload_client_script.h"
R"HTML(
bindUploadQueue(document.getElementById('books'));
)HTML"
#include "screenshot_client_script.h"
#include "local_portal_script.h"
R"HTML(</script></body></html>)HTML"
