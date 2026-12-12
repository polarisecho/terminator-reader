R"PAPER(
:root {
  color-scheme: light;
  --paper: #f8f1df;
  --card: var(--paper);
  --ink: #232f38;
  --muted: #505050;
  --line: #aaa;
  --accent: #490f12;
  --accent-hover: var(--accent);
  --accent-soft: var(--paper);
  --surface: var(--paper);
  --danger: var(--accent);
  --serif: Georgia, 'Songti SC', SimSun, serif;
}
* { box-sizing: border-box; }
body {
  margin: 0;
  background: var(--paper);
  color: var(--ink);
  isolation: isolate;
  position: relative;
  min-height: 100vh;
}
.paper-shadows {
  position: absolute;
  inset: 0;
  width: 100%;
  height: 100%;
  overflow: hidden;
  pointer-events: none;
  z-index: -1;
  fill: var(--ink);
}

.paper-shadows .red-shadow {
  fill: var(--accent);
}
.shell {
  max-width: 1100px;
  margin: auto;
  padding: 28px 38px 0;
}
.shell > header {
  min-height: 120px;
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 14px;
  margin-bottom: 12px;
  padding: 20px 25px;
  border: 2px solid var(--ink);
  background: var(--accent);
  color: var(--card);
}

.shell :is(nav, .subnav) {
  display: grid;
  grid-auto-flow: column;
  grid-auto-columns: minmax(0, 1fr);
  gap: 1px;
  margin-bottom: 24px;
  border: 2px solid var(--ink);
  background: var(--accent);
}
.shell :is(nav, .subnav) button {
  min-height: 42px;
  min-width: 0;
  border: 0;
  padding: 10px 4px;
  background: var(--accent);
  color: var(--card);
  font-weight: 660;
}
.shell :is(nav, .subnav) button:is([aria-selected=true], [aria-pressed=true]) {
  background: var(--paper);
  color: var(--accent);
  outline-color: var(--accent);
}
@media (max-width: 640px) {
  .shell { padding: 16px 18px 0; }
  .shell > header {
    min-height: 100px;
    padding: 14px;
    margin-bottom: 8px;
  }
  .shell :is(nav, .subnav) button {
    padding-inline: 2px;
    font-size: clamp(11px, 3.45vw, 15px);
    line-height: 1.25;
  }
}
)PAPER"
