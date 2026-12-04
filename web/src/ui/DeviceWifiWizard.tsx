import { useEffect, useState } from 'react';
import { type Json, isJson, jsonObjects, optBoolean, optInt, optJSONArray, optText } from '@/bridge/Json';
import { FilledTonalButton, OutlinedButton, OutlinedTextField, Text } from '@/m3';
import { MaterialIcon } from '@/res/Icon';
import { aircast, md } from '@/theme/Colors';
import { DeviceDisclosure, SecretField } from '@/ui/DeviceKit';
import { useValue } from '@/kotlin/State';
import { deviceServed } from '@/app/DeviceLink';
import { type DeviceRefusal, NO_ANSWER, deviceCall, deviceRead } from '@/ui/DeviceView';

export type WifiNetwork = { readonly ssid: string; readonly signal: number; readonly secured: boolean; readonly active: boolean };

export type WifiScan = { readonly networks: readonly WifiNetwork[]; readonly cached: boolean; readonly scannedAt: string };

export type WifiReopen = { readonly host: string; readonly hostname: string; readonly tailnet: boolean };

export const parseReopen = (json: Json | null): WifiReopen => ({ host: optText(json, 'host'), hostname: optText(json, 'hostname'), tailnet: optBoolean(json, 'tailnet') });

export type AppPlace = { readonly pathname: string; readonly hash: string };

export type WifiJoin = { readonly attempt: number; readonly target: string; readonly status: string; readonly instructions: boolean };

type JoinProblem = { readonly message: string; readonly field: 'ssid' | 'psk' };

export const parseWifiScan = (json: unknown): WifiScan | null =>
  isJson(json)
    ? {
        networks: jsonObjects(optJSONArray(json, 'networks')).map((it) => ({ ssid: optText(it, 'ssid'), signal: optInt(it, 'signal'), secured: optBoolean(it, 'secured'), active: optBoolean(it, 'active') })),
        cached: optBoolean(json, 'cached'),
        scannedAt: optText(json, 'scannedAt'),
      }
    : null;

const TYPE_IT = 'type the name exactly as printed on your router';

const clockText = (iso: string): string => {
  const at = new Date(iso);
  return Number.isNaN(at.getTime()) ? '' : ` at ${at.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' })}`;
};

export const scanHint = (scan: WifiScan | null | 'failed'): string =>
  scan === null
    ? 'Pick a nearby network or type its name.'
    : scan === 'failed'
      ? `Can't scan right now — ${TYPE_IT}.`
      : scan.cached
        ? `Can't scan while the hotspot is on — these were seen before it came up${clockText(scan.scannedAt)}. If yours is missing, ${TYPE_IT}.`
        : scan.networks.length === 0
          ? `No networks found — ${TYPE_IT}.`
          : 'Pick a nearby network or type its name.';

export const wifiJoinProblem = (ssid: string, psk: string, pickedSecured: string): JoinProblem | null => {
  const name = ssid.trim();
  if (name === '') return { message: 'Enter your network name first.', field: 'ssid' };
  if (psk === '' && pickedSecured !== '' && pickedSecured === name) return { message: `“${name}” is a secured network — enter its password.`, field: 'psk' };
  if (psk !== '' && (psk.length < 8 || psk.length > 63)) return { message: 'Password must be 8–63 characters, or blank for an open network.', field: 'psk' };
  return null;
};

export const joinOutcome = (join: WifiJoin, refusal: DeviceRefusal | null): WifiJoin =>
  refusal === null
    ? { ...join, status: `✓ Connected to “${join.target}” — it's now the active link.` }
    : refusal === NO_ANSWER
      ? { ...join, status: "Lost contact with the device — it may be switching networks. If it doesn't come back, reconnect using the steps below." }
      : { ...join, instructions: false, status: `✗ ${refusal.message || "Couldn't join that network."}` };

export const reopenLink = (host: string, served: boolean, at: AppPlace): string => (host === '' ? '' : served ? `http://${host}${at.pathname}${at.hash}` : `http://${host}`);

export const reopenLabel = (url: string): string => (url === '' ? "the device's address on your network" : url.replace(/^https?:\/\//, ''));

const NO_JOIN: WifiJoin = { attempt: 0, target: '', status: '', instructions: false };

export const WifiWizard = ({ reopen }: { reopen: WifiReopen }) => {
  const [joining, setJoining] = useState(false);
  const [join, setJoin] = useState<WifiJoin>(NO_JOIN);
  const [ssid, setSsid] = useState('');
  const [psk, setPsk] = useState('');
  const [pickedSecured, setPickedSecured] = useState('');
  const [problem, setProblem] = useState<JoinProblem | null>(null);
  const [scanning, setScanning] = useState(false);
  const [scan, setScan] = useState<WifiScan | null | 'failed'>(null);
  const runScan = () => {
    setScanning(true);
    void deviceRead('/api/v1/network/wifi/networks', parseWifiScan).then((found) => {
      setScanning(false);
      setScan(found ?? 'failed');
    });
  };
  useEffect(() => {
    runScan();
  }, []);
  const networks = scan === null || scan === 'failed' ? [] : scan.networks;
  const pick = (network: WifiNetwork) => {
    setSsid(network.ssid);
    setPsk('');
    setPickedSecured(network.secured ? network.ssid : '');
  };
  const connect = () => {
    const refused = wifiJoinProblem(ssid, psk, pickedSecured);
    setProblem(refused);
    if (refused !== null) return;
    const target = ssid.trim();
    const attempt = join.attempt + 1;
    setJoin({ attempt, target, status: `Switching to “${target}”…`, instructions: true });
    setJoining(true);
    void deviceCall('POST', '/api/v1/network/wifi/join', { ssid: target, psk }).then((refusal) => setJoin((current) => (current.attempt === attempt ? joinOutcome(current, refusal) : current)));
  };
  const back = () => {
    setJoining(false);
    setJoin((current) => ({ ...current, attempt: current.attempt + 1 }));
  };
  if (joining) return <WifiJoining join={join} reopen={reopen} onBack={back} />;
  return (
    <div className="flex flex-col gap-3 px-list py-2" role="group" aria-label="Join a Wi-Fi network">
      <div className="flex items-center gap-3">
        <Text typography="bodySmall" color={md('onSurfaceVariant')} className="min-w-0 flex-1">
          {scanning && scan === null ? 'Looking for nearby networks…' : scanHint(scan)}
        </Text>
        <OutlinedButton enabled={!scanning} onClick={runScan}>
          {scanning ? 'Scanning…' : 'Scan again'}
        </OutlinedButton>
      </div>
      {networks.length > 0 ? (
        <ul aria-label="Nearby networks" className="flex flex-col gap-1.5">
          {networks.map((network) => (
            <li key={network.ssid}>
              <button
                type="button"
                onClick={() => pick(network)}
                className="flex min-h-12 w-full items-center justify-between gap-3 rounded-shape-md border border-outline-variant px-4 text-left hover:bg-[color-mix(in_srgb,var(--md-on-surface)_8%,transparent)]"
              >
                <span className="flex min-w-0 items-center gap-2">
                  <Text typography="bodyLarge" maxLines={1} ellipsis>
                    {network.ssid}
                  </Text>
                  {network.active ? (
                    <Text typography="labelSmall" color={aircast('success')}>
                      connected
                    </Text>
                  ) : null}
                </span>
                <span className="flex shrink-0 items-center gap-2">
                  <Text typography="bodySmall" color={md('onSurfaceVariant')}>{`${network.signal}%`}</Text>
                  {network.secured ? <MaterialIcon name="lock" size={18} label="secured" style={{ color: md('onSurfaceVariant') }} /> : null}
                </span>
              </button>
            </li>
          ))}
        </ul>
      ) : null}
      <div className="grid gap-3 sm:grid-cols-2">
        <OutlinedTextField
          label="Network name (SSID)"
          ariaLabel="Network name (SSID)"
          value={ssid}
          placeholder="your Wi-Fi name"
          autoCorrect={false}
          isError={problem?.field === 'ssid'}
          onValueChange={setSsid}
          onDone={connect}
        />
        <SecretField label="Password" value={psk} isError={problem?.field === 'psk'} supportingText="Leave blank for an open network." onValueChange={setPsk} />
      </div>
      {problem !== null ? (
        <div role="alert">
          <Text typography="bodyMedium" color={md('error')}>
            {problem.message}
          </Text>
        </div>
      ) : null}
      <div className="flex flex-wrap items-center justify-between gap-3">
        <Text typography="bodySmall" color={md('onSurfaceVariant')}>
          Saved — the device rejoins it on every boot.
        </Text>
        <FilledTonalButton onClick={connect}>Connect</FilledTonalButton>
      </div>
    </div>
  );
};

export const WifiJoin = ({ reopen, initiallyOpen = false }: { reopen: WifiReopen; initiallyOpen?: boolean }) => (
  <DeviceDisclosure title="Join a Wi-Fi network" summary="Connect this device to your Wi-Fi. It leaves the recovery hotspot and rejoins on every boot." initiallyOpen={initiallyOpen}>
    <WifiWizard reopen={reopen} />
  </DeviceDisclosure>
);

const Hint = ({ text }: { text: string }) => (
  <Text typography="bodySmall" color={md('onSurfaceVariant')}>
    {text}
  </Text>
);

const WifiJoining = ({ join, reopen, onBack }: { join: WifiJoin; reopen: WifiReopen; onBack: () => void }) => {
  const link = reopenLink(reopen.host, useValue(deviceServed), window.location);
  return (
    <div className="flex flex-col gap-3 px-list py-2" role="group" aria-label="Joining a Wi-Fi network">
      <div role="status">
        <Text typography="bodyLarge">{join.status}</Text>
      </div>
      {join.instructions && reopen.tailnet ? (
        <div role="note" aria-label="How to reach the device again" className="flex flex-col gap-2 rounded-shape-md bg-surface-container-high px-4 py-3">
          <Text typography="bodyMedium" color={md('onSurfaceVariant')}>
            This device is in fight mode: it does not answer on the local network. Once it is on <strong className="text-on-surface">{join.target}</strong> it rejoins Tailscale by itself.
          </Text>
          <Text typography="bodyMedium" color={md('onSurfaceVariant')}>
            Open{' '}
            {link === '' ? (
              reopenLabel(link)
            ) : (
              <a href={link} target="_blank" rel="noopener" className="font-mono break-all text-on-surface underline">
                {reopenLabel(link)}
              </a>
            )}{' '}
            in a minute or two.
          </Text>
        </div>
      ) : null}
      {join.instructions && !reopen.tailnet ? (
        <div role="note" aria-label="How to reach the device again" className="flex flex-col gap-2 rounded-shape-md bg-surface-container-high px-4 py-3">
          <Text typography="bodyMedium" color={md('onSurfaceVariant')}>
            The recovery hotspot is turning off. To reach the device again:
          </Text>
          <ol className="ml-5 list-decimal">
            <li>
              <Text typography="bodyMedium" color={md('onSurfaceVariant')}>
                On your phone or laptop, join <strong className="text-on-surface">{join.target}</strong>.
              </Text>
            </li>
            <li>
              <Text typography="bodyMedium" color={md('onSurfaceVariant')}>
                Open{' '}
                {link === '' ? (
                  reopenLabel(link)
                ) : (
                  <a href={link} target="_blank" rel="noopener" className="font-mono break-all text-on-surface underline">
                    {reopenLabel(link)}
                  </a>
                )}{' '}
                on that network.
              </Text>
            </li>
          </ol>
          {link !== '' ? (
            <Hint text={`Doesn't open? Android and some Windows PCs can't open .local names — find ${reopen.hostname} in your router's list of connected devices and open its address instead.`} />
          ) : null}
          <Hint text="This page is served over the link that's going away, so it can't refresh itself." />
          <Hint text={`If the drone's hotspot comes back within a minute, the join failed — rejoin the hotspot and the Wi-Fi card says why.`} />
        </div>
      ) : null}
      <div>
        <OutlinedButton onClick={onBack}>← Back</OutlinedButton>
      </div>
    </div>
  );
};
