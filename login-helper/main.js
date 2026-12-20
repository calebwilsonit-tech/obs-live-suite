'use strict';

// TikTok login window for the OBS Live Suite plugin. Opens TikTok's own login
// page, waits for the session cookie TikTok sets, prints the tiktok.com
// cookies as one JSON line on stdout, and exits. The plugin never sees the
// password. Usage: obs-tiktok-login --profile=<dir>

const { app, BrowserWindow, session } = require('electron');

const profileArg = process.argv.find((a) => a.startsWith('--profile='));
if (profileArg) app.setPath('userData', profileArg.slice('--profile='.length));

const PARTITION = 'persist:tiktok';
const LOGIN_URL = 'https://www.tiktok.com/login';
const UA = `Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/${process.versions.chrome} Safari/537.36`;

let finished = false;

async function finish(ses) {
  if (finished) return;
  finished = true;
  const cookies = await ses.cookies.get({ domain: 'tiktok.com' });
  process.stdout.write(`${JSON.stringify({ cookies: cookies.map((c) => ({ name: c.name, value: c.value })) })}\n`);
  app.exit(0);
}

app.on('window-all-closed', () => {
  if (!finished) {
    process.stdout.write(`${JSON.stringify({ cancelled: true })}\n`);
    app.exit(1);
  }
});

app.whenReady().then(() => {
  const ses = session.fromPartition(PARTITION);
  const win = new BrowserWindow({
    width: 520,
    height: 780,
    title: 'Log in to TikTok',
    autoHideMenuBar: true,
    webPreferences: { partition: PARTITION, contextIsolation: true, nodeIntegration: false, sandbox: true },
  });
  win.webContents.setUserAgent(UA);
  // Keep OAuth popups (Google, Apple, ...) inside the same login session.
  win.webContents.setWindowOpenHandler(({ url }) => (/^https:\/\//.test(url)
    ? { action: 'allow', overrideBrowserWindowOptions: { autoHideMenuBar: true, webPreferences: { partition: PARTITION } } }
    : { action: 'deny' }));
  ses.cookies.on('changed', (_e, cookie, _cause, removed) => {
    if (removed || !/^sessionid(_ss)?$/.test(cookie.name) || !cookie.value) return;
    // Give TikTok a moment to set the rest of its cookies (region, IDC).
    setTimeout(() => finish(ses), 1500);
  });
  win.loadURL(LOGIN_URL);
});
