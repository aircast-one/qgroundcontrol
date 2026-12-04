import { expect, test as base, type Page } from '@playwright/test';
import { closeSettings, flyNow, mapOrMapButton, openMenu, test as hosted } from './fixtures';

const DEVICE = 'http://localhost:18780';
const SILENT = 'http://localhost:18788';
const FIGHT = 'http://localhost:18789';
const UPLINKED = 'http://localhost:18792';
const TAILNET = 'http://localhost:18793';
const TAILNET_NO_APP = 'http://localhost:18794';
const TAILNET_NO_DEVICE = 'http://localhost:18795';
const NOBODY_SECURE = 'https://localhost:18796';
const UPGRADING = 'localhost:18786';
const SECURE = 'localhost:18785';
const PLAIN_UPGRADING = 'http://aircast-device.test:18786';
const SBS1 = 30003;
const UPLOADS = 18782;

type Stats = { uploads: string[]; firmware: number[]; relays: string[]; store: string; tcpHeartbeats: number; tracks: string[]; secure: string[] };

const stats = async (): Promise<Stats> => (await fetch(`${DEVICE}/stats`)).json() as Promise<Stats>;

const test = base.extend<{ deviceAt: string; device: Page }>({
  deviceAt: [DEVICE, { option: true }],
  device: async ({ page, deviceAt }, use) => {
    const errors: string[] = [];
    page.on('pageerror', (error) => errors.push(error.message));
    await page.addLocatorHandler(page.getByRole('dialog').filter({ hasText: 'did not respond to request for parameters' }), (dialog) => dialog.getByRole('button', { name: 'OK' }).click());
    await page.goto(`${deviceAt}/`);
    await expect(mapOrMapButton(page)).toBeVisible({ timeout: 60_000 });
    await expect(page.getByRole('button', { name: /Change flight mode/ }).first()).toBeVisible({ timeout: 60_000 });
    await use(page);
    expect(errors, 'uncaught page errors').toEqual([]);
  },
});

const forgetDeviceSettings = async () => {
  await fetch(`${DEVICE}/fly/settings`, { method: 'PUT', body: JSON.stringify({ text: '' }) });
};

test.beforeEach(forgetDeviceSettings);
hosted.beforeEach(forgetDeviceSettings);

const settingsPage = async (page: Page, tab: string, name: RegExp) => {
  await openMenu(page, 'Settings');
  await page.getByRole('tablist').getByRole('tab', { name: tab }).click();
  const row = page.getByRole('button', { name }).first();
  await expect(async () => {
    if (await row.isVisible()) await row.click();
    await expect(page.getByRole('button', { name: 'Back', exact: true })).toBeVisible({ timeout: 2_000 });
  }).toPass({ timeout: 30_000 });
};

const typeSetting = async (page: Page, label: string, value: string) => {
  const field = page.getByRole('textbox', { name: label });
  await field.fill(value);
  await field.press('Enter');
};

test('a device page reads an ADS-B server on its network through the device', async ({ device }) => {
  await openMenu(device, 'Settings');
  await device.getByPlaceholder('Search settings').fill('ADS-B');
  await device.getByRole('switch', { name: 'Show nearby aircraft (ADS-B)' }).click();
  await expect.poll(async () => (await stats()).relays.some((query) => query.includes(`tcp=127.0.0.1%3A${SBS1}`)), { timeout: 30_000 }).toBe(true);
  await expect(device.getByText(/ADSB Server Error/)).toHaveCount(0);
});

test('a device page uploads a PX4 log kept on the device to a server without CORS', async ({ device }) => {
  await fetch(`${DEVICE}/fly/files/Aircast/Logs/001-2026-10-18-03-00-00-000.ulg`, { method: 'PUT', body: 'ULog-e2e' });
  await settingsPage(device, 'General', /^PX4 log transfer/);
  await typeSetting(device, 'Email Address', 'pilot@example.com');
  await typeSetting(device, 'Upload URL', `http://127.0.0.1:${UPLOADS}/upload`);
  await device.getByRole('checkbox', { name: '001-2026-10-18-03-00-00-000' }).check();
  await device.getByRole('button', { name: 'Upload…' }).click();
  await device.getByRole('dialog').getByRole('button', { name: 'Ok', exact: true }).click();
  await expect.poll(async () => (await stats()).uploads.find((sent) => sent.includes('ULog-e2e')) ?? '', { timeout: 60_000 }).toContain('filename="001-2026-10-18-03-00-00-000.ulg"');
  await expect(device.getByText('Uploaded')).toBeVisible({ timeout: 30_000 });
});

test('a device page flashes the flight controller on the device', async ({ device }) => {
  await openMenu(device, 'Analyze');
  await device.getByRole('button', { name: /^Firmware/ }).click();
  await device.getByRole('radio', { name: 'Flight controller on the Aircast device' }).click();
  await device.getByRole('checkbox', { name: 'Advanced settings' }).check();
  await device.getByRole('button', { name: /^Firmware, / }).click();
  await device.getByRole('menuitem', { name: 'A firmware file' }).click();
  const chooser = device.waitForEvent('filechooser');
  await device.getByRole('button', { name: 'Choose file' }).click();
  await (await chooser).setFiles({ name: 'copter.apj', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify({ board_id: 50, image: 'eJwDAAAAAAE=', image_size: 0 })) });
  await device.getByRole('button', { name: 'Flash', exact: true }).click();
  await expect(device.getByText('Upgrade complete', { exact: true })).toBeVisible({ timeout: 60_000 });
  expect((await stats()).firmware.length).toBeGreaterThan(0);
});

test('a device page reaches a TCP vehicle on its network through the device', async ({ device }) => {
  await settingsPage(device, 'Transmission', /^Links/);
  await device.getByRole('button', { name: 'Add a link' }).click();
  await expect(device.getByRole('button', { name: /^Wi-Fi or network/ })).toBeVisible();
  await device.getByRole('button', { name: /^Connect to an address \(TCP\)/ }).click();
  await device.getByRole('textbox', { name: 'Address', exact: true }).fill('127.0.0.1');
  await device.getByRole('textbox', { name: 'Port' }).fill('18784');
  await device.getByRole('button', { name: 'Connect', exact: true }).click();
  await expect.poll(async () => (await stats()).relays.some((query) => query.includes('tcp=127.0.0.1%3A18784')), { timeout: 30_000 }).toBe(true);
  await expect.poll(async () => (await stats()).tcpHeartbeats, { timeout: 30_000 }).toBeGreaterThan(0);
});

test('a device page sends a UDP link to the server still typed on its form', async ({ device }) => {
  await settingsPage(device, 'Transmission', /^Links/);
  await device.getByRole('button', { name: 'Add a link' }).click();
  await device.getByRole('button', { name: /^Wi-Fi or network/ }).click();
  await device.getByRole('textbox', { name: 'Listening port' }).fill('18791');
  await device.getByRole('textbox', { name: 'Server address' }).fill('127.0.0.1:18783');
  await device.getByRole('button', { name: 'Connect', exact: true }).click();
  await expect.poll(async () => (await stats()).relays.some((query) => query.includes('udp=18791&to=127.0.0.1%3A18783')), { timeout: 30_000 }).toBe(true);
});

test('a device page draws what the device detects on its camera', async ({ device }) => {
  await device.evaluate(async ([module, port]) => {
    const { Qgc } = (await import(module)) as { Qgc: { set: (path: string, value: unknown) => Promise<unknown> } };
    await Qgc.set('settings.appSettings.detectionsHttpPort', port);
  }, ['/src/bridge/Qgc.ts', 18780] as const);
  await expect(device.locator('svg rect').first(), 'the detection box, drawn before any tracked box another test left on the shared device').toBeVisible({ timeout: 60_000 });
});

test('a device page tracks what the pilot boxes with the device tracker', async ({ device }) => {
  await device.evaluate(async ([module, port]) => {
    const { Qgc } = (await import(module)) as { Qgc: { set: (path: string, value: unknown) => Promise<unknown> } };
    await Qgc.set('settings.appSettings.detectionsHttpPort', port);
  }, ['/src/bridge/Qgc.ts', 18780] as const);
  const detected = device.locator('svg rect').first();
  await expect(detected).toBeVisible({ timeout: 60_000 });
  await device.evaluate(async (module) => {
    const { Qgc } = (await import(module)) as { Qgc: { set: (path: string, value: unknown) => Promise<unknown> } };
    await Qgc.set('vehicle.cameraManager.currentCameraInstance.trackingEnabled', true);
  }, '/src/bridge/Qgc.ts');
  await flyNow(device);
  const at = await detected.boundingBox();
  if (at === null) throw new Error('the detection is not on screen');
  await device.mouse.move(at.x + 2, at.y + 20);
  await device.mouse.down();
  await device.mouse.move(at.x + 30, at.y + 46, { steps: 5 });
  await device.mouse.up();
  await expect.poll(async () => (await stats()).tracks.find((sent) => sent.startsWith('PUT /api/v1/cameras/e2e/track/visual')) ?? '', { timeout: 30_000 }).toMatch(/"w":0\.\d+/);
  await expect(device.getByText('car 90%')).toBeVisible();
});

test('the Device tab holds the device pages, drawn natively, and device trouble shows in the fly view', async ({ device }) => {
  await device.getByRole('button', { name: 'e2e-device: No camera yet' }).click();
  await expect(device.getByRole('tablist').getByRole('tab', { name: 'Device' })).toHaveAttribute('aria-selected', 'true');
  await expect(device.getByText('Before you fly')).toBeVisible();
  await device.getByRole('button', { name: /^Connection/ }).click();
  await expect(device.getByText('Connection', { exact: true }).first()).toBeVisible();
  await expect(device.locator('iframe')).toHaveCount(0);
  await device.getByRole('button', { name: 'Back', exact: true }).click();
  await expect(device.getByText('Before you fly')).toBeVisible();
  await device.getByRole('button', { name: 'Camera not set up' }).click();
  await expect(device.getByText('Cameras', { exact: true }).first()).toBeVisible();
  await expect(device.locator('iframe')).toHaveCount(0);
  await device.getByRole('button', { name: 'Back', exact: true }).click();
  await expect(device.getByText('Before you fly')).toBeVisible();
});

test('the Connection page keeps the uplink switch history under the last switch', async ({ device }) => {
  await device.getByRole('button', { name: 'e2e-device: No camera yet' }).click();
  await device.getByRole('button', { name: /^Connection/ }).click();
  await expect(device.getByText('Moved 2 min ago: from LTE (wwan0) to Starlink (eth1)')).toBeVisible();
  const history = device.getByRole('button', { name: /^Switch history\s*3 switches/ });
  await expect(history).toHaveAttribute('aria-expanded', 'false');
  await history.click();
  const switches = device.getByRole('list', { name: 'Uplink switches' }).getByRole('listitem');
  await expect(switches).toHaveCount(3);
  await expect(switches.first()).toContainText('LTE (wwan0) → Starlink (eth1)');
  await expect(switches.first()).toContainText('2 min ago');
  await expect(switches.first()).toContainText('Starlink came back and reaches the internet');
  await expect(switches.last()).toContainText('Starlink (eth1) → Wi-Fi (wlan0)');
});

test.describe('an aircraft that names its uplink', () => {
  test.use({ deviceAt: UPLINKED });

  test('the link cell names the uplink in use and its sheet lists every switch, newest first, with no modem rows when there is no modem', async ({ device }) => {
    await flyNow(device);
    await openMenu(device, 'All status');
    const cell = device.getByRole('button', { name: 'Starlink', exact: true });
    await expect(cell).toBeVisible({ timeout: 60_000 });
    await cell.click();
    const sheet = device.getByRole('dialog').filter({ hasText: 'Aircraft link' });
    await expect(sheet.getByText(/^Uplink:\s+Starlink$/)).toBeVisible();
    await expect(sheet.getByText(/→/)).toHaveText([/^\d\d:\d\d:\d\d\s+LTE → Starlink$/, /^\d\d:\d\d:\d\d\s+Wi-Fi → LTE$/]);
    await expect(sheet.getByText(/^(Signal|Network|Modem|Video bitrate):/), 'the aircraft sent no modem report').toHaveCount(0);
    await expect(sheet.getByText(/up to the last hour$/)).toHaveCount(0);
  });
});

test('on a desktop the device home is a dashboard, with device health beside the checks', async ({ device }) => {
  await device.getByRole('button', { name: 'e2e-device: No camera yet' }).click();
  const checks = device.getByRole('region', { name: 'Before you fly' });
  const health = device.getByRole('region', { name: 'Device health' });
  await expect(health).toBeVisible();
  const [left, right] = await Promise.all([checks.boundingBox(), health.boundingBox()]);
  expect(left).not.toBeNull();
  expect(right).not.toBeNull();
  expect(right!.x).toBeGreaterThanOrEqual(left!.x + left!.width);
  expect(right!.y).toBeLessThan(left!.y + left!.height);
});

test('on a desktop the flight log lists the runs beside the chosen run, with its files at hand', async ({ device }) => {
  await device.getByRole('button', { name: 'e2e-device: No camera yet' }).click();
  await device.getByRole('button', { name: /^Flight log/ }).click();
  const runs = device.getByRole('list', { name: 'Runs' });
  const chosen = device.getByRole('region', { name: 'Thu 29 Oct, 20:56' });
  await expect(chosen.getByText('siyi stopped sending video')).toBeVisible();
  await expect(chosen.getByRole('link', { name: 'CSV' })).toBeVisible();
  const [list, detail] = await Promise.all([runs.boundingBox(), chosen.boundingBox()]);
  expect(detail!.x).toBeGreaterThanOrEqual(list!.x + list!.width);
  await runs.getByRole('button', { name: /^Thu 29 Oct, 20:50/ }).click();
  await expect(device.getByRole('region', { name: 'Thu 29 Oct, 20:50' }).getByText('Nothing worth recording')).toBeVisible();
  await expect(runs.getByRole('button', { name: /^Thu 29 Oct, 20:50/ })).toHaveAttribute('aria-current', 'true');
});

test('a device page offers its synthetic view on every visit, even after it was removed', async ({ device }) => {
  const offered = async () => {
    await device.getByRole('button', { name: /^Cameras, showing/ }).click();
    await expect(device.getByRole('menuitem', { name: /Synthetic view/ })).toBeVisible();
    await device.keyboard.press('Escape');
  };
  await device.addLocatorHandler(device.getByRole('dialog').filter({ hasText: /transfer failed|did not take the go-to point/ }), (dialog) => dialog.getByRole('button', { name: 'OK' }).click());
  await offered();
  const sources = device.getByRole('button', { name: /^Video sources/ });
  const synthetic = device.getByRole('button', { name: /Synthetic view/ });
  await openMenu(device, 'Settings');
  await device.getByRole('tablist').getByRole('tab', { name: 'Camera' }).click();
  await expect(async () => {
    if (await sources.isVisible()) await sources.click();
    if (await synthetic.isVisible()) await synthetic.click();
    const remove = device.getByRole('button', { name: 'Remove' });
    if (await remove.isVisible()) await remove.click();
    await expect(device.getByRole('button', { name: 'Add a video source' })).toBeVisible({ timeout: 2_000 });
    await expect(synthetic).toHaveCount(0);
  }).toPass({ timeout: 45_000 });
  await closeSettings(device);
  await device.reload();
  await offered();
});

hosted('an app served elsewhere connects to a device by its address and remembers it until let go', async ({ app }) => {
  await openMenu(app, 'Settings');
  await app.getByRole('tablist').getByRole('tab', { name: 'Device' }).click();
  const address = app.getByRole('textbox', { name: 'Device address' });
  const connect = app.getByRole('button', { name: 'Connect', exact: true });
  await address.fill('localhost:1');
  await connect.click();
  await expect(app.getByText(/^localhost:1 did not answer as an Aircast device/)).toBeVisible({ timeout: 30_000 });
  await address.fill(new URL(DEVICE).host);
  await connect.click();
  await expect(app.getByText('Before you fly')).toBeVisible({ timeout: 30_000 });
  await expect(app.getByText(new URL(DEVICE).host, { exact: true })).toBeVisible();
  await app.reload();
  await app.getByRole('button', { name: 'e2e-device: No camera yet' }).click();
  await expect(app.getByText('Before you fly')).toBeVisible();
  await Promise.all([app.waitForEvent('load'), app.getByRole('button', { name: 'Disconnect' }).click()]);
  await openMenu(app, 'Settings');
  await app.getByRole('tablist').getByRole('tab', { name: 'Device' }).click();
  await expect(app.getByRole('textbox', { name: 'Device address' })).toBeVisible();
});

hosted('an app served elsewhere moves to the https address the device names, so nothing it loads is insecure', async ({ app }) => {
  await openMenu(app, 'Settings');
  await app.getByRole('tablist').getByRole('tab', { name: 'Device' }).click();
  await app.getByRole('textbox', { name: 'Device address' }).fill(UPGRADING);
  await app.getByRole('button', { name: 'Connect', exact: true }).click();
  await expect(app.getByText('Before you fly')).toBeVisible({ timeout: 30_000 });
  await expect(app.getByText(SECURE, { exact: true })).toBeVisible();
  await expect.poll(async () => (await stats()).secure, { timeout: 30_000 }).toContain('/api/v1/views/aircraft/events');
  await Promise.all([app.waitForEvent('load'), app.getByRole('button', { name: 'Disconnect' }).click()]);
});

test('a pilot looking for the RTSP and telemetry links finds them by search and from the Transmission tab', async ({ device }) => {
  await openMenu(device, 'Settings');
  await device.getByRole('textbox', { name: 'Search settings' }).fill('rtsp');
  await device.getByRole('button', { name: /^Ground station links/ }).click();
  await expect(device.getByText('rtsp://e2e-device:8554/e2e')).toBeVisible();
  await expect(device.getByText('e2e-device:14550')).toBeVisible();
  await device.getByRole('tablist').getByRole('tab', { name: 'Transmission' }).click();
  await device.getByRole('button', { name: /^Ground station links.*RTSP video, MAVLink telemetry/ }).click();
  await expect(device.getByText('rtsp://e2e-device:8554/e2e')).toBeVisible();
});

const handoffPrompt = (page: Page) => page.getByRole('dialog').filter({ has: page.getByRole('heading', { name: 'Connect to this device?' }) });

const passWelcome = (page: Page) =>
  page.addLocatorHandler(page.getByRole('dialog').filter({ has: page.getByRole('heading', { name: 'Welcome to Aircast' }) }), (welcome) => welcome.getByRole('button', { name: 'Continue' }).click());

const deviceTab = async (page: Page) => {
  await openMenu(page, 'Settings');
  await page.getByRole('tablist').getByRole('tab', { name: 'Device' }).click();
};

const flies = async (page: Page, at: string) => {
  await expect(page.getByRole('button', { name: /Change flight mode/ }).first()).toBeVisible({ timeout: 60_000 });
  expect(new URL(page.url()).origin).toBe(at);
};

base('a page opened over the tailnet hands off to the hosted app, which asks once, then flies the device over its https address', async ({ page, baseURL }) => {
  await passWelcome(page);
  await page.goto(`${TAILNET}/`);
  await page.waitForURL(`${baseURL}/**`, { timeout: 30_000 });
  await handoffPrompt(page).getByRole('button', { name: 'Connect', exact: true }).click();
  await expect(handoffPrompt(page)).toBeHidden({ timeout: 30_000 });
  await expect.poll(() => new URL(page.url()).hash).toBe('');
  await deviceTab(page);
  await expect(page.getByText(SECURE, { exact: true })).toBeVisible({ timeout: 30_000 });

  await page.goto(`${TAILNET}/`);
  await page.waitForURL(`${baseURL}/**`, { timeout: 30_000 });
  await expect.poll(() => new URL(page.url()).hash, { timeout: 30_000 }).toBe('');
  await expect(handoffPrompt(page)).toHaveCount(0);
});

base('a link that names a device is only followed once the pilot agrees', async ({ page, baseURL }) => {
  await passWelcome(page);
  await page.goto(`${baseURL}/#connect=${encodeURIComponent(`https://${SECURE}`)}`);
  await handoffPrompt(page).getByRole('button', { name: 'Not now' }).click();
  await expect.poll(() => new URL(page.url()).hash).toBe('');
  await deviceTab(page);
  await expect(page.getByRole('textbox', { name: 'Device address' })).toBeVisible();
});

base('a device a link names that does not answer is said so, and the link is kept to try again', async ({ page, baseURL }) => {
  await passWelcome(page);
  await page.goto(`${baseURL}/#connect=${encodeURIComponent(NOBODY_SECURE)}`);
  await handoffPrompt(page).getByRole('button', { name: 'Connect', exact: true }).click();
  await expect(handoffPrompt(page).getByRole('button', { name: 'Try again' })).toBeVisible({ timeout: 30_000 });
  expect(new URL(page.url()).hash).toContain('connect=');
});

base('a page opened over the tailnet with #local stays on the device', async ({ page }) => {
  await page.goto(`${TAILNET}/#local`);
  await flies(page, TAILNET);
});

base('a page opened over the tailnet stays on the device when the hosted app does not answer, and logs why', async ({ page }) => {
  await page.goto(`${TAILNET_NO_APP}/`);
  await flies(page, TAILNET_NO_APP);
  await openMenu(page, 'Settings');
  await page.getByRole('tablist').getByRole('tab', { name: 'General' }).click();
  await page.getByRole('button', { name: 'App log', exact: true }).click();
  await page.getByPlaceholder('Search…').fill('handoff');
  await expect(page.getByText('handoff stayed reason=app-unreachable page=localhost:18794')).toBeVisible({ timeout: 30_000 });
});

base('a page opened over the tailnet stays on the device when its https address does not answer', async ({ page }) => {
  await page.goto(`${TAILNET_NO_DEVICE}/`);
  await flies(page, TAILNET_NO_DEVICE);
});

base('a page the device served over http flies from there, even when the device names an https address', async ({ page }) => {
  await page.goto(`http://${UPGRADING}/`);
  await expect(mapOrMapButton(page)).toBeVisible({ timeout: 60_000 });
  await expect(page.getByRole('button', { name: /Change flight mode/ }).first()).toBeVisible({ timeout: 60_000 });
  expect(new URL(page.url()).origin).toBe(`http://${UPGRADING}`);
});

base('a page the device served over plain http, where Chrome hides USB, opens on the https name the device holds a certificate for when asked', async ({ page }) => {
  await page.goto(`${PLAIN_UPGRADING}/`);
  await expect(page.getByRole('button', { name: /Change flight mode/ }).first()).toBeVisible({ timeout: 60_000 });
  await openMenu(page, 'Settings');
  await page.getByRole('tablist').getByRole('tab', { name: 'Control' }).click();
  await expect(page.getByRole('button', { name: 'Allow a USB port' })).toHaveCount(0);
  await Promise.all([page.waitForURL(`https://${SECURE}/**`), page.getByRole('button', { name: 'Open over https' }).click()]);
  await openMenu(page, 'Settings');
  await page.getByRole('tablist').getByRole('tab', { name: 'Control' }).click();
  await expect(page.getByRole('button', { name: 'Allow a USB port' })).toBeVisible();
});

base('a page the device served stays on http when its https name never answers, as it must once the cloud is gone', async ({ page }) => {
  const started = Date.now();
  await page.goto('http://localhost:18787/');
  await expect(mapOrMapButton(page)).toBeVisible({ timeout: 60_000 });
  await expect(page.getByRole('button', { name: /Change flight mode/ }).first()).toBeVisible({ timeout: 60_000 });
  expect(new URL(page.url()).origin).toBe('http://localhost:18787');
  expect(Date.now() - started).toBeLessThan(30_000);
});

base('a device that hears no flight controller says so and opens its telemetry page', async ({ page }) => {
  await page.goto(`${SILENT}/`);
  const status = page.getByRole('button', { name: /^No flight controller/ });
  await expect(status).toBeVisible({ timeout: 60_000 });
  await status.click();
  const sheet = page.getByRole('dialog');
  await expect(sheet.getByText('Aircast e2e-device hears no flight controller. Check it is plugged in and powered on.')).toBeVisible();
  await expect(sheet.getByText('New drone? Flash an Aircast card')).toHaveCount(0);
  await sheet.getByRole('button', { name: 'Check device telemetry' }).click();
  const fc = page.getByRole('region', { name: 'Status' });
  await expect(fc.getByText("Plug the flight controller's USB port into this device with a data cable. Wires on the Pi's pins aren't detected.")).toBeVisible();
  await expect(page.getByRole('region', { name: 'Connect another ground station' }).getByText('e2e-device:14550')).toBeVisible();
});

base('a ground-station endpoint asks for an address only when the device sends to one', async ({ page }) => {
  await page.goto(`${DEVICE}/#device=/telemetry`);
  const rows = page.getByRole('group', { name: 'Endpoint' });
  await expect(rows.first().getByRole('textbox', { name: 'Port' })).toHaveValue('14550', { timeout: 60_000 });
  await expect(rows.first().getByRole('textbox')).toHaveCount(1);
  await expect(rows.first()).toContainText('connects to this device on this port');

  await rows.first().getByRole('button', { name: 'Connection type' }).click();
  await page.getByRole('menuitemcheckbox', { name: 'UDP · Send to a ground station' }).click();
  await expect(rows.first().getByRole('textbox', { name: 'Ground station address' })).toBeVisible();
});

base('on a desktop the Fly screen says what the device is missing and opens its telemetry page', async ({ page }) => {
  await page.goto(`${SILENT}/`);
  await page.getByRole('button', { name: 'Map', exact: true }).click({ timeout: 60_000 });
  await expect(page.getByText('Aircast e2e-device hears no flight controller. Check it is plugged in and powered on.')).toBeVisible({ timeout: 60_000 });
  await page.getByRole('button', { name: 'Check device', exact: true }).click();
  await expect(page.getByRole('region', { name: 'Status' }).getByRole('note', { name: 'No flight controller found' })).toBeVisible();
});

base('a device page the device does not have says so instead of waiting forever', async ({ page }) => {
  await page.goto(`${DEVICE}/#device=/streaming`);
  await expect(page.getByRole('status').filter({ hasText: 'does not have this page yet. Update its software, then come back.' })).toBeVisible({ timeout: 30_000 });
});

base('on a phone the device page offers to check the device, not to add a link', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await page.goto(`${SILENT}/`);
  await expect(page.getByRole('button', { name: 'Check device' })).toBeVisible({ timeout: 60_000 });
  await expect(page.getByRole('button', { name: 'Add a link' })).toHaveCount(0);
});

base('a device in fight mode records nothing, not even in the browser', async ({ page }) => {
  await page.addLocatorHandler(page.getByRole('dialog').filter({ hasText: 'did not respond to request for parameters' }), (dialog) => dialog.getByRole('button', { name: 'OK' }).click());
  await page.goto(`${FIGHT}/`);
  await expect(page.getByRole('button', { name: /Change flight mode/ }).first()).toBeVisible({ timeout: 60_000 });
  await expect.poll(() => page.locator('video').first().evaluate((element: HTMLVideoElement) => element.videoWidth), { timeout: 30_000 }).toBeGreaterThan(0);
  await expect(page.getByText('Fight mode: nothing is recorded.').first()).toBeVisible({ timeout: 15_000 });
  await expect(page.getByRole('button', { name: 'Start recording' }).first()).toBeDisabled();
  const asked = await page.evaluate(
    async (module) => ((await import(module)) as { Qgc: { invoke: (path: string) => Promise<unknown> } }).Qgc.invoke('video.startRecording'),
    '/src/bridge/Qgc.ts',
  );
  expect(asked, 'the core refuses even when asked directly').not.toBe(true);
  await expect(page.getByRole('button', { name: 'Stop recording' })).toHaveCount(0);
});

test('two apps open on one device keep each other’s settings: a save carries only its own changes', async ({ device, browser }) => {
  const deviceText = async () => ((await (await fetch(`${DEVICE}/fly/settings`)).json()) as { text: string }).text;
  const elsewhere = await browser.newContext();
  const other = await elsewhere.newPage();
  await other.goto(`${DEVICE.replace('localhost', '127.0.0.1')}/`);
  await expect(mapOrMapButton(other)).toBeVisible({ timeout: 60_000 });
  await openMenu(device, 'Settings');
  await device.getByRole('textbox', { name: 'Search settings' }).fill('ADS-B');
  await device.getByRole('switch', { name: 'Show nearby aircraft (ADS-B)' }).click();
  await expect.poll(deviceText, { timeout: 10_000 }).toContain('adsbServerConnectEnabled="true"');
  await openMenu(other, 'Settings');
  await other.getByRole('textbox', { name: 'Search settings' }).fill('sticks');
  await other.getByRole('switch', { name: 'Enabled' }).click();
  await expect.poll(deviceText, { message: 'the second app saved its sticks', timeout: 10_000 }).toContain('virtualJoystick="true"');
  expect(await deviceText(), 'owel-red-01 lost a switch each time an app opened before it saved its whole copy over it').toContain('adsbServerConnectEnabled="true"');
  await other.getByRole('textbox', { name: 'Search settings' }).fill('ADS-B');
  await expect(other.getByRole('switch', { name: 'Show nearby aircraft (ADS-B)' }), 'and the second app took the first one’s switch on board').toBeChecked();
  await elsewhere.close();
});

test('settings live on the device, so another address or browser for it opens with them', async ({ device, browser }) => {
  await openMenu(device, 'Settings');
  await device.getByRole('textbox', { name: 'Search settings' }).fill('ADS-B');
  await device.getByRole('switch', { name: 'Show nearby aircraft (ADS-B)' }).click();
  await expect(device.getByRole('switch', { name: 'Show nearby aircraft (ADS-B)' })).toBeChecked();
  await expect.poll(async () => ((await (await fetch(`${DEVICE}/fly/settings`)).json()) as { text: string }).text, { timeout: 10_000 }).toContain('adsbServerConnectEnabled="true"');
  const elsewhere = await browser.newContext();
  const other = await elsewhere.newPage();
  await other.goto(`${DEVICE.replace('localhost', '127.0.0.1')}/`);
  await expect(mapOrMapButton(other)).toBeVisible({ timeout: 60_000 });
  await openMenu(other, 'Settings');
  await other.getByRole('textbox', { name: 'Search settings' }).fill('ADS-B');
  await expect(other.getByRole('switch', { name: 'Show nearby aircraft (ADS-B)' })).toBeChecked();
  await elsewhere.close();
});
