import { DeviceColumns, DeviceDisclosure, DeviceForm, DeviceSection, DeviceSwitchRow, DeviceText, DeviceWaiting } from '@/ui/DeviceKit';
import { StatusLine } from '@/ui/DeviceKitSettings';
import type { DeviceScreenProps } from '@/ui/DeviceScreens';
import { type PublicSharing, type RadioSettings, parseVideo } from '@/ui/DeviceVideo';
import { useDeviceView } from '@/ui/DeviceView';
import { SetupRow } from '@/ui/SetupRow';

export const VideoScreen = ({ onOpen }: DeviceScreenProps) => {
  const view = useDeviceView('video', parseVideo);
  if (view === null) return <DeviceWaiting page="video" />;
  const sharing = (
    <>
      <SharingSection sharing={view.sharing} />
      <StatusLine text="These apply to every camera on this device. Which camera goes where is set on the camera itself." />
    </>
  );
  return (
    <>
      {view.radio !== null ? <DeviceColumns left={<RadioSection radio={view.radio} />} right={sharing} /> : sharing}
      <SetupRow title={view.engineering.title} subtitle={view.engineering.summary} icon="ic_terminal" onClick={() => onOpen(view.engineering.href)} />
    </>
  );
};

const RadioSection = ({ radio }: { radio: RadioSettings }) => (
  <DeviceSection title="Packet radio" badge={radio.status}>
    <DeviceText text="The channel has to match the ground station exactly — a mismatch looks the same as a dead radio. Saving restarts the radio, so the link drops for a few seconds." />
    <DeviceForm
      method="PUT"
      path="/api/v1/settings/radio"
      submit="Save"
      success="Radio settings applied."
      note="Restarts the radio."
      confirm={{ title: 'Restart the radio?', text: 'Change the radio and restart it? The link drops for a few seconds — do this on the ground.', confirm: 'Restart' }}
      fields={[
        { name: 'channel', label: 'Channel', value: radio.channel, keyboard: 'number', hint: '1-14 on 2.4 GHz, 32-177 on 5 GHz. 165 is 5825 MHz.' },
        { name: 'region', label: 'Region', value: radio.region, hint: 'Two-letter country code for the regulatory domain. BO permits the highest transmit power.' },
        { name: 'tx_power', label: 'Transmit power', value: radio.txPower, keyboard: 'number', placeholder: 'driver default', hint: '0-30. Leave empty for the driver default — the legal ceiling and the heat the adapter can shed are both airframe-specific.' },
      ]}
    />
    <DeviceDisclosure title="Technical details">
      <DeviceText text={radio.details} />
    </DeviceDisclosure>
  </DeviceSection>
);

const SharingSection = ({ sharing }: { sharing: PublicSharing }) => (
  <DeviceSection title="Public share links" badge={sharing.status}>
    <DeviceText text={sharing.needsCloud && !sharing.on ? 'Connect this device to the Aircast cloud first, then turn this on.' : 'Each camera gets a link anyone can open in a browser, with no login and no VPN.'} />
    <DeviceSwitchRow
      title="Give every camera a public share link"
      checked={sharing.on}
      enabled={sharing.on || !sharing.needsCloud}
      on={{ method: 'PUT', path: '/api/v1/settings/sharing', body: { enabled: 'true' } }}
      off={{ method: 'PUT', path: '/api/v1/settings/sharing', body: { enabled: 'false' } }}
      success="Public sharing is on."
      offSuccess="Public sharing is off. Links you sent stop working."
    />
  </DeviceSection>
);
