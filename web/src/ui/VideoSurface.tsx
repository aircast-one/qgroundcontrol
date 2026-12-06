import { type HTMLAttributes, type PointerEvent, type RefObject, useContext, useEffect, useMemo, useRef, useState } from 'react';
import { AppCommands, VideoCommands } from '@/bridge/BridgeCommands';
import { Qgc } from '@/bridge/Qgc';
import { settingControl, useQgcBool, useQgcPath, useQgcValue } from '@/bridge/QgcState';
import { BACKUP_POLL_MS, backupVideoStep, startingBackupVideo } from '@/core/backupVideo';
import { type NativePlayer, VIDEO_LOG, playNative, playsNatively } from '@/core/nativeVideo';
import { pictureStream, recordStream } from '@/core/recorder';
import { playHls } from '@/core/hls';
import { type PlaybackReport, playWhep } from '@/core/whep';
import { useUpdatedRef } from '@/kotlin/Compose';
import { mutableStateOf, useValue } from '@/kotlin/State';
import { createDocument } from '@/kotlin/Platform';
import { same } from '@/kotlin/Std';
import { Surface, Text, TextButton } from '@/m3';
import { ObstacleVideoOverlay } from '@/map/ObstacleOverlay';
import { Drawable } from '@/res/Icon';
import type { DrawableName } from '@/res/drawables';
import { AircastSpace, Color, aircast, withAlpha } from '@/theme/Colors';
import { type AppNavigationState, LocalAppNavigation } from '@/ui/AppNavigation';
import { CAMERA_VIEW, cameraReading } from '@/ui/CameraControl';
import { type CameraEntry, CameraStatus } from '@/ui/Cameras';
import { CameraStatusDot, showCamera, useCamerasReading, useShownSecondCamera } from '@/ui/CameraSwitch';
import { DetectionOverlay } from '@/ui/DetectionOverlay';
import { type DeviceStatus, useDeviceStatus } from '@/ui/DeviceStatus';
import { type FlyScreenState, LocalFlyScreenState } from '@/ui/FlyScreenState';
import { Rect, activate, useElementSize } from '@/ui/FlyShell';
import { useHasVehicle } from '@/ui/FlyState';
import { GIMBAL_INDICATOR_PATH, GimbalScreenControl, onScreenGimbal } from '@/ui/GimbalIndicator';
import { wheelScale } from '@/ui/Map3dView';
import { LocalNoVideoSize, NoVideoPanel, NoVideoSize, deviceNeeds, openCameraSetup, useCameraMissing } from '@/ui/NoVideoPanel';
import { DEVICE_TELEMETRY, OFFLINE_SHEET, OFFLINE_STATUS_VIEW, type OfflineStatus, offlineStatus, openAddLink, openDeviceTelemetry } from '@/ui/OfflineStatusSheet';
import { OSD_SCRIM, osdShadow } from '@/ui/Osd';
import { mainVideoStats } from '@/ui/OsdDetails';
import { type PicturePress, type PictureSpot, PictureMark, usePictureHold } from '@/ui/PictureHold';
import { ProximityRadarOverlay } from '@/ui/ProximityRadar';
import { SYNTHETIC_SOURCE, SyntheticView, shownCameraStatus, useRememberSyntheticAvailable, useRememberSyntheticChosen, useSyntheticPage } from '@/ui/SyntheticView';
import { TrackingBoxOverlay } from '@/ui/TrackingBoxOverlay';
import { VideoArOverlay } from '@/ui/VideoAr';
import { usePointerGestures } from '@/ui/VideoGestures';
import { VideoStatsPill } from '@/ui/VideoStatsPill';
import { BUFFERED_RECORDING_REFUSED, BUFFERED_VIDEO_NOTE, BUFFERED_VIDEO_SHORT, TRY_LOW_LATENCY, VIDEO_VIEW, type SourceSize, type VideoReading, hlsEndpoint, nativeRecordingFile, streamUri, videoReading, whepEndpoint, whepRestarts, whepToken } from '@/ui/VideoView';

export const CAMERA_STEP_ZOOM = 'vehicle.cameraManager.currentCameraInstance.stepZoom';

export const pinchStep = (scale: number): number => (scale < 1 ? Math.round(scale * -10) : Math.round(scale));

const spread = (points: ReadonlyMap<number, { x: number; y: number }>): number => {
  const [first, second] = [...points.values()];
  return first === undefined || second === undefined ? 0 : Math.hypot(first.x - second.x, first.y - second.y);
};

const WHEEL_PINCH_GAP_MS = 250;

const gestureScale = (event: Event): number => ('scale' in event && typeof event.scale === 'number' ? event.scale : 1);

const usePinchZoom = (enabled: boolean, node: RefObject<HTMLElement | null>): HTMLAttributes<HTMLElement> => {
  const live = useUpdatedRef(enabled);
  const pinch = useMemo(() => {
    const state = { points: new Map<number, { x: number; y: number }>(), scale: 1, sent: 0, gesturing: false, wheelAt: -Infinity };
    const begin = () => {
      state.scale = 1;
      state.sent = 0;
    };
    const scaleTo = (scale: number) => {
      state.scale = scale;
      const step = pinchStep(scale);
      if (step !== state.sent) void Qgc.invoke(CAMERA_STEP_ZOOM, step);
      state.sent = step;
    };
    const press = (event: PointerEvent<HTMLElement>) => {
      if (!live.current) return;
      if (state.points.size === 0) begin();
      state.points = new Map(state.points).set(event.pointerId, { x: event.clientX, y: event.clientY });
      if (state.points.size >= 2) event.stopPropagation();
    };
    const move = (event: PointerEvent<HTMLElement>) => {
      if (!state.points.has(event.pointerId)) return;
      const before = spread(state.points);
      state.points = new Map(state.points).set(event.pointerId, { x: event.clientX, y: event.clientY });
      if (state.points.size < 2) return;
      event.stopPropagation();
      event.preventDefault();
      const after = spread(state.points);
      scaleTo(before > 0 && after > 0 ? state.scale * (after / before) : state.scale);
    };
    const release = (event: PointerEvent<HTMLElement>) => {
      if (!state.points.has(event.pointerId)) return;
      if (state.points.size >= 2) event.stopPropagation();
      state.points = new Map([...state.points].filter(([pointer]) => pointer !== event.pointerId));
    };
    const gestureStart = (event: Event) => {
      if (!live.current) return;
      event.preventDefault();
      state.gesturing = true;
      begin();
    };
    const gestureChange = (event: Event) => {
      if (!state.gesturing) return;
      event.preventDefault();
      scaleTo(gestureScale(event));
    };
    const gestureEnd = () => {
      state.gesturing = false;
    };
    const wheel = (event: WheelEvent) => {
      if (!event.ctrlKey || !live.current) return;
      event.preventDefault();
      if (state.gesturing) return;
      if (event.timeStamp - state.wheelAt > WHEEL_PINCH_GAP_MS) begin();
      state.wheelAt = event.timeStamp;
      scaleTo(state.scale * wheelScale(event.deltaY, event.deltaMode));
    };
    const listeners = [
      ['gesturestart', gestureStart],
      ['gesturechange', gestureChange],
      ['gestureend', gestureEnd],
      ['wheel', wheel as (event: Event) => void],
    ] as const;
    const attach = (element: HTMLElement) => {
      listeners.map(([type, listener]) => element.addEventListener(type, listener, { passive: false }));
      return () => listeners.map(([type, listener]) => element.removeEventListener(type, listener));
    };
    return { attach, props: { onPointerDownCapture: press, onPointerMoveCapture: move, onPointerUpCapture: release, onPointerCancelCapture: release } };
  }, []);
  useEffect(() => {
    const element = node.current;
    if (element === null) return undefined;
    const detach = pinch.attach(element);
    return () => void detach();
  }, [pinch, node]);
  return pinch.props;
};

const NoVideoArea = ({ underFlyChrome, thumb, video }: { underFlyChrome: boolean; thumb: boolean; video: VideoReading | null }) =>
  underFlyChrome ? null : (
    <div className="flex size-full items-center justify-center">
      <LocalNoVideoSize.Provider value={thumb ? NoVideoSize.Thumb : NoVideoSize.Full}>
        <NoVideoPanel video={video} />
      </LocalNoVideoSize.Provider>
    </div>
  );

export const looksForAircraft = (connected: boolean, video: VideoReading | null, syntheticChosen = false): boolean => !connected && (video?.available !== true || syntheticChosen);

export const FlyNoVideoMessage = () => {
  const videoJson = useQgcPath(VIDEO_VIEW);
  const video = useMemo(() => videoReading(videoJson), [videoJson]);
  const syntheticChosen = useRememberSyntheticChosen();
  const connected = useHasVehicle();
  const synthetic = useRememberSyntheticAvailable();
  const { ref, size } = useElementSize();
  if (looksForAircraft(connected, video, syntheticChosen)) return <AwaitingAircraftLine syntheticChosen={syntheticChosen} />;
  if (synthetic) return null;
  const compact = size.height < NO_VIDEO_FULL_HEIGHT || size.width < NO_VIDEO_FULL_WIDTH;
  return (
    <div ref={ref} className="flex size-full items-center justify-center">
      <LocalNoVideoSize.Provider value={compact ? NoVideoSize.Pill : NoVideoSize.Full}>
        <NoVideoPanel video={video} />
      </LocalNoVideoSize.Provider>
    </div>
  );
};

export type AwaitingStep = { readonly name: 'AddCamera' | 'SetUpTelemetry' | 'PlugIn'; readonly ordinal: number; readonly icon: DrawableName };

export const AwaitingStep = {
  AddCamera: { name: 'AddCamera', ordinal: 0, icon: 'ic_videocam' },
  SetUpTelemetry: { name: 'SetUpTelemetry', ordinal: 1, icon: 'ic_link' },
  PlugIn: { name: 'PlugIn', ordinal: 2, icon: 'ic_usb' },
} as const satisfies Record<string, AwaitingStep>;

export const awaitingStep = (noCamera: boolean, device: DeviceStatus | null, offline: OfflineStatus | null): AwaitingStep => {
  const telemetryMissing = device === null ? offline?.noLinks === true && !offline.busy : deviceNeeds(device, DEVICE_TELEMETRY);
  if (noCamera) return AwaitingStep.AddCamera;
  return telemetryMissing ? AwaitingStep.SetUpTelemetry : AwaitingStep.PlugIn;
};

export const awaitingText = (step: AwaitingStep, syntheticChosen: boolean): string => {
  if (step === AwaitingStep.AddCamera) return 'Add a camera to see video';
  if (step === AwaitingStep.SetUpTelemetry) return 'Set up telemetry to connect your aircraft';
  return syntheticChosen ? 'Plug in your aircraft to start the synthetic view' : 'Plug in your aircraft to start video';
};

const openAwaitingStep = (step: AwaitingStep, onDevice: boolean, navigation: AppNavigationState, flyScreen: FlyScreenState): void => {
  if (step === AwaitingStep.PlugIn) flyScreen.requestedSheet.value = OFFLINE_SHEET;
  else if (step === AwaitingStep.AddCamera) openCameraSetup(onDevice, navigation);
  else if (onDevice) openDeviceTelemetry();
  else openAddLink(navigation);
};

const AwaitingAircraftLine = ({ syntheticChosen }: { syntheticChosen: boolean }) => {
  const device = useDeviceStatus();
  const noCamera = useCameraMissing();
  const offlineJson = useQgcPath(OFFLINE_STATUS_VIEW);
  const offline = useMemo(() => offlineStatus(offlineJson), [offlineJson]);
  const navigation = useContext(LocalAppNavigation);
  const flyScreen = useContext(LocalFlyScreenState);
  const step = awaitingStep(noCamera, device, offline);
  const tint = withAlpha(aircast('outdoorForeground'), AWAITING_ALPHA);
  return (
    <div className="flex size-full items-center justify-center px-4">
      <button type="button" className="flex items-center gap-2 rounded-full px-3 py-2 hover:bg-white/10" onClick={() => openAwaitingStep(step, device !== null, navigation, flyScreen)}>
        <Drawable name={step.icon} size={18} className="shrink-0" style={{ color: tint }} />
        <Text typography="bodyMedium" color={tint} textAlign="center" className="underline underline-offset-4">
          {awaitingText(step, syntheticChosen)}
        </Text>
        <Drawable name="ic_chevron_right" size={18} className="shrink-0" style={{ color: tint }} />
      </button>
    </div>
  );
};

const AWAITING_ALPHA = 0.7;

export const centredRegion = (region: Rect, centreX: number, minWidth: number): Rect => {
  const half = Math.min(centreX - region.left, region.right - centreX);
  return half * 2 >= minWidth ? Rect(centreX - half, region.top, centreX + half, region.bottom) : region;
};

const isEmpty = (rect: Rect): boolean => rect.left >= rect.right || rect.top >= rect.bottom;

const overlaps = (rect: Rect, other: Rect): boolean => !(rect.right <= other.left || other.right <= rect.left || rect.bottom <= other.top || other.bottom <= rect.top);

const contains = (rect: Rect, other: Rect): boolean => rect.left <= other.left && rect.top <= other.top && rect.right >= other.right && rect.bottom >= other.bottom;

const sidesAround = (room: Rect, obstacle: Rect, gap: number): readonly Rect[] => [
  Rect(obstacle.right + gap, room.top, room.right, room.bottom),
  Rect(room.left, room.top, obstacle.left - gap, room.bottom),
  Rect(room.left, obstacle.bottom + gap, room.right, room.bottom),
  Rect(room.left, room.top, room.right, obstacle.top - gap),
];

const distinct = (rooms: readonly Rect[]): readonly Rect[] => rooms.filter((room, index) => rooms.findIndex((other) => same(other, room)) === index);

export const messageRegion = (free: Rect, obstacles: readonly Rect[], gap: number, minWidth: number, minHeight: number): Rect | null => {
  const fits = (room: Rect) => room.width >= minWidth && room.height >= minHeight;
  const rooms = obstacles
    .filter((it) => !isEmpty(it))
    .reduce<readonly Rect[]>((found, obstacle) => {
      const split = distinct(found.flatMap((room) => (overlaps(room, obstacle) ? sidesAround(room, obstacle, gap).filter(fits) : [room])));
      return split.filter((room) => !split.some((other) => !same(other, room) && contains(other, room)));
    }, [free].filter(fits));
  return rooms.reduce<Rect | null>((best, room) => (best === null || room.width * room.height > best.width * best.height ? room : best), null);
};

export const VideoSurface = ({
  className,
  expanded = false,
  fullScreen = false,
  onClick = () => undefined,
  onDoubleTap = () => undefined,
  onGround = null,
  groundSpot = null,
}: {
  className?: string;
  expanded?: boolean;
  fullScreen?: boolean;
  onClick?: () => void;
  onDoubleTap?: () => void;
  onGround?: ((press: PicturePress) => void) | null;
  groundSpot?: PictureSpot | null;
}) => {
  const videoJson = useQgcPath(VIDEO_VIEW);
  const video = useMemo(() => videoReading(videoJson), [videoJson]);
  const synthetic = useRememberSyntheticAvailable();
  const secondCamera = useShownSecondCamera();

  if (video?.available === false && !(synthetic && expanded)) {
    if (synthetic) return <SyntheticThumb className={className} />;
    if (!expanded) return null;
    return (
      <Surface className={`size-full ${className ?? ''}`} color={Color.Black}>
        <NoVideoArea underFlyChrome={expanded && !fullScreen} thumb={false} video={video} />
      </Surface>
    );
  }

  const second = expanded ? secondCamera : null;
  return (
    <div className={`flex ${className ?? ''}`}>
      <MainPane
        video={video}
        synthetic={synthetic}
        className="h-full min-w-0 flex-1"
        expanded={expanded}
        fullScreen={fullScreen}
        onClick={onClick}
        onDoubleTap={onDoubleTap}
        onGround={expanded ? onGround : null}
        groundSpot={groundSpot}
        backupAllowed={second === null}
      />
      {second !== null ? <SecondPane camera={second} className="h-full min-w-0 flex-1" /> : null}
    </div>
  );
};

export const SYNTHETIC_THUMB_LABEL = 'Synthetic view';

const SyntheticThumb = ({ className }: { className?: string }) => (
  <Surface className={`@container size-full ${className ?? ''}`} color={aircast('outdoorBackground')} contentColor={aircast('outdoorForeground')}>
    <div className="flex size-full flex-col items-center justify-center gap-1">
      <Drawable name="ic_explore" size={24} label={SYNTHETIC_THUMB_LABEL} />
      <span aria-hidden className="hidden @min-[120px]:block">
        <Text typography="labelMedium" color={aircast('outdoorForeground')}>
          {SYNTHETIC_THUMB_LABEL}
        </Text>
      </span>
    </div>
  </Surface>
);

const numberOf = (value: unknown): number | null => {
  if (typeof value === 'number') return value;
  if (value === null || value === undefined) return null;
  const text = String(value).trim();
  const parsed = Number(text);
  return text === '' || Number.isNaN(parsed) ? null : parsed;
};

const fitOf = (value: unknown): number => {
  if (typeof value === 'number') return Math.trunc(value);
  const text = value === null || value === undefined ? '' : String(value).trim();
  return /^[+-]?\d+$/.test(text) ? Number(text) : VIDEO_FIT_HEIGHT;
};

const MainPane = ({
  video,
  synthetic,
  className,
  expanded,
  fullScreen,
  onClick,
  onDoubleTap,
  onGround,
  groundSpot,
  backupAllowed,
}: {
  video: VideoReading | null;
  synthetic: boolean;
  className: string;
  expanded: boolean;
  fullScreen: boolean;
  onClick: () => void;
  onDoubleTap: () => void;
  onGround: ((press: PicturePress) => void) | null;
  groundSpot: PictureSpot | null;
  backupAllowed: boolean;
}) => {
  const cameraJson = useQgcPath(CAMERA_VIEW);
  const zoomable = useMemo(() => cameraReading(cameraJson)?.hasZoom === true, [cameraJson]);
  const showGrid = useQgcBool(settingControl('settings.videoSettings.gridLines'));
  const fitMode = useQgcValue(settingControl('settings.videoSettings.videoFit'));
  const aspectSetting = useQgcValue(settingControl('settings.videoSettings.aspectRatio'));
  const aspect = videoAspect(video?.sourceSize ?? null, numberOf(aspectSetting));
  const backup = useBackupVideo(backupAllowed);
  const decoding = video?.decoding === true || backup.standingIn;
  const { ref, size, node } = useElementSize();
  const pinch = usePinchZoom(expanded && zoomable, node);
  const taps = usePointerGestures(expanded && decoding ? { onDoubleTap } : null);
  const gimbalJson = useQgcPath(GIMBAL_INDICATOR_PATH);
  const holdDrives = useMemo(() => {
    const control = onScreenGimbal(gimbalJson);
    return control !== null && control.enabled && control.clickAndDrag;
  }, [gimbalJson]);
  const hold = usePictureHold(decoding ? onGround : null, false, !holdDrives);
  const [contentWidth, contentHeight] = videoContentSize(size.width, size.height, aspect, fitOf(fitMode));
  const press: HTMLAttributes<HTMLElement> = expanded ? { ...pinch, ...taps } : { role: 'button', tabIndex: 0, onClick, onKeyDown: activate(onClick) };

  return (
    <div ref={ref} {...press} className={`relative flex items-center justify-center overflow-hidden ${expanded ? 'touch-none' : ''} ${className}`}>
      <div {...hold} className="relative flex-none" style={{ width: contentWidth, height: contentHeight }}>
        <div className="absolute inset-0 isolate">
          {backup.camera !== null ? <VideoChannelSurface channel={PIP_VIDEO_CHANNEL} className={`absolute inset-0 size-full ${backup.standingIn ? 'z-10' : ''}`} onFrames={backup.backupFrames} /> : null}
          <VideoChannelSurface channel={MAIN_VIDEO_CHANNEL} className="absolute inset-0 size-full" onFrames={backup.camera === null ? null : backup.mainFrames} />
        </div>
        {decoding ? (
          <>
            {showGrid && !fullScreen ? <VideoGrid className="absolute inset-0 size-full" /> : null}
            {expanded ? <VideoArOverlay className="absolute inset-0 size-full" /> : null}
            <ProximityRadarOverlay className="absolute inset-0 size-full" />
            <ObstacleVideoOverlay className="absolute inset-0 size-full" showText={expanded} />
            {expanded ? <GimbalScreenControl className="absolute inset-0 size-full" /> : null}
            <DetectionOverlay className="absolute inset-0 size-full" />
            <TrackingBoxOverlay className="absolute inset-0 size-full" />
            {expanded ? <VideoStatsPill className="absolute inset-0 size-full" /> : null}
            {groundSpot !== null ? <PictureMark spot={groundSpot} /> : null}
          </>
        ) : null}
        {expanded ? <BufferedVideoNote channel={MAIN_VIDEO_CHANNEL} playing={decoding} text={BUFFERED_VIDEO_NOTE} /> : null}
        {backup.standingIn && backup.camera !== null ? <BackupVideoNote camera={backup.camera} /> : null}
      </div>
      {!decoding && synthetic && !expanded ? (
        <SyntheticThumb className="absolute inset-0" />
      ) : !decoding && synthetic ? (
        <SyntheticView className="absolute inset-0 size-full" aimable standIn={video?.standIn ?? null} onGround={onGround} groundSpot={groundSpot} />
      ) : !decoding ? (
        <Surface className="absolute inset-0 size-full" color={expanded ? Color.Black : aircast('outdoorBackground')}>
          <NoVideoArea underFlyChrome={expanded && !fullScreen} thumb={!expanded} video={video} />
        </Surface>
      ) : null}
    </div>
  );
};

export const backupVideoNote = (title: string): string => `Main video lost. Showing ${title}.`;

const BackupVideoNote = ({ camera }: { camera: CameraEntry }) => (
  <div role="status" className="pointer-events-none absolute inset-x-0 bottom-2 flex justify-center px-3">
    <div className="rounded-shape-sm px-3 py-1" style={{ background: OSD_SCRIM }}>
      <Text typography="labelMedium" color={Color.White}>
        {backupVideoNote(camera.title)}
      </Text>
    </div>
  </div>
);

export const BACKUP_VIDEO_SETTING = 'settings.videoSettings.backupVideo';

type BackupVideoUse = { camera: CameraEntry | null; standingIn: boolean; mainFrames: (frames: number) => void; backupFrames: (frames: number) => void };

const useBackupVideo = (allowed: boolean): BackupVideoUse => {
  const wanted = useQgcBool(settingControl(BACKUP_VIDEO_SETTING));
  const cameras = useCamerasReading();
  const slot = allowed && wanted ? (cameras?.pip.slot ?? null) : null;
  const camera = slot === null ? null : (cameras?.cameras.find((it) => it.slot === slot) ?? null);
  const playing = camera !== null;
  const counted = useRef({ main: 0, backup: 0 });
  const [standingIn, setStandingIn] = useState(false);
  const feeds = useMemo(
    () => ({
      mainFrames: (frames: number) => void Object.assign(counted.current, { main: frames }),
      backupFrames: (frames: number) => void Object.assign(counted.current, { backup: frames }),
    }),
    [],
  );
  useEffect(() => {
    if (!playing) return undefined;
    const held = { state: startingBackupVideo };
    const timer = setInterval(() => {
      const next = backupVideoStep(held.state, counted.current.main, counted.current.backup, performance.now());
      if (next.standingIn !== held.state.standingIn) void AppCommands.recordLog(VIDEO_LOG, `event=${next.standingIn ? 'backup_shown' : 'main_shown'} main_frames=${next.main.frames} backup_frames=${next.backup.frames}`).catch(() => false);
      held.state = next;
      setStandingIn(next.standingIn);
      backupShown.value = next.standingIn;
    }, BACKUP_POLL_MS);
    return () => {
      clearInterval(timer);
      setStandingIn(false);
      backupShown.value = false;
    };
  }, [playing]);
  return { camera, standingIn: playing && standingIn, ...feeds };
};

const backupShown = mutableStateOf(false);

export const useBackupShown = (): boolean => useValue(backupShown);

const SecondPane = ({ camera, className }: { camera: CameraEntry; className: string }) => {
  const page = useSyntheticPage();
  const show = () => showCamera(camera.slot);
  const streamed = camera.source !== SYNTHETIC_SOURCE;
  return (
    <div className={`relative overflow-hidden ${className}`} style={{ marginInlineStart: PANE_DIVIDER }}>
      <div role="button" tabIndex={0} aria-label={`Second camera, ${camera.title}`} aria-description={`Make ${camera.title} the main view`} onClick={show} onKeyDown={activate(show)} className="absolute inset-0 cursor-pointer">
        {streamed ? <VideoChannelSurface channel={PIP_VIDEO_CHANNEL} className="absolute inset-0 size-full" /> : <SyntheticView className="absolute inset-0 size-full" aimable={false} />}
        {camera.status !== CameraStatus.Live ? (
          <div className="absolute inset-0 flex items-center justify-center" style={{ background: aircast('outdoorBackground') }}>
            <Text typography="labelLarge" color={aircast('outdoorForeground')}>
              {camera.status.label}
            </Text>
          </div>
        ) : null}
        <div className={`absolute start-0 top-0 flex items-center ${osdShadow()}`} style={{ padding: AircastSpace.s2, gap: AircastSpace.s1 }}>
          <CameraStatusDot status={shownCameraStatus(camera, true, page)} />
          <Text typography="labelMedium" color={aircast('outdoorForeground')} maxLines={1}>
            {camera.short}
          </Text>
        </div>
      </div>
      {streamed ? <BufferedVideoNote channel={PIP_VIDEO_CHANNEL} playing={camera.status === CameraStatus.Live} text={BUFFERED_VIDEO_SHORT} /> : null}
    </div>
  );
};

export const PANE_DIVIDER = 2;

export const MAIN_VIDEO_CHANNEL = 0;
export const PIP_VIDEO_CHANNEL = 1;

export class PipSurfaces {
  private attached = 0;

  constructor(private readonly report: (shown: boolean) => void) {}

  created(): void {
    this.attached = this.attached + 1;
    this.report(this.attached > 0);
  }

  destroyed(): void {
    this.attached = this.attached - 1;
    this.report(this.attached > 0);
  }
}

const pipSurfaces = new PipSurfaces((shown) => void VideoCommands.setPipShown(shown));

export const BufferedVideoNote = ({ channel, playing, text }: { channel: number; playing: boolean; text: string }) => {
  const buffered = hlsEndpoint(useQgcPath(VIDEO_VIEW), channel) !== null && playing;
  return (
    <div role="status" className="pointer-events-none absolute inset-x-0 top-2 flex justify-center px-3">
      {buffered ? (
        <div className="pointer-events-auto flex items-center gap-2 rounded-shape-sm py-1 ps-3 pe-1" style={{ background: OSD_SCRIM }}>
          <Text typography="labelMedium" color={Color.White}>
            {text}
          </Text>
          <TextButton className="underline" contentColor={Color.White} onClick={() => void VideoCommands.tryLowLatency(channel)}>
            {TRY_LOW_LATENCY}
          </TextButton>
        </div>
      ) : null}
    </div>
  );
};

export const VideoChannelSurface = ({ channel, className, onFrames = null }: { channel: number; className?: string; onFrames?: ((frames: number) => void) | null }) => {
  const view = useQgcPath(VIDEO_VIEW);
  const endpoint = whepEndpoint(view, channel);
  const buffered = hlsEndpoint(view, channel);
  const stream = __DESKTOP__ ? streamUri(view, channel) : null;
  const native = stream !== null && playsNatively(stream) ? stream : null;
  const restarts = whepRestarts(view, channel);
  const whepRestart = native === null ? restarts : null;
  const token = whepToken(view, channel);
  const heldToken = useUpdatedRef(token);
  const tokenAwaited = token === '';
  const recordingFile = channel === MAIN_VIDEO_CHANNEL ? nativeRecordingFile(view) : null;
  const video = useRef<HTMLVideoElement>(null);
  const canvas = useRef<HTMLCanvasElement>(null);
  const player = useRef<NativePlayer | null>(null);
  const restartsSeen = useRef(restarts);
  useEffect(() => {
    if (channel !== PIP_VIDEO_CHANNEL) return undefined;
    pipSurfaces.created();
    return () => pipSurfaces.destroyed();
  }, [channel]);
  useEffect(() => {
    const element = video.current;
    const painted = canvas.current;
    const main = channel === MAIN_VIDEO_CHANNEL;
    const surface = Symbol('main video');
    const report = (reading: PlaybackReport) => {
      void VideoCommands.reportPlayback(channel, reading);
      if (main && reading.running && reading.stats !== null) mainVideoStats.set(surface, reading.stats);
      else if (main) mainVideoStats.remove(surface);
    };
    const nativePlayer = native !== null && painted !== null ? playNative(painted, native, report, (reason) => void VideoCommands.reportRecordingFailed(reason)) : null;
    player.current = nativePlayer;
    restartsSeen.current = restarts;
    const stop = nativePlayer?.stop ?? (element === null ? null : buffered !== null ? playHls(element, buffered, report) : endpoint !== null && !tokenAwaited ? playWhep(element, endpoint, report, () => heldToken.current) : null);
    return () => {
      stop?.();
      player.current = null;
      mainVideoStats.remove(surface);
    };
  }, [endpoint, buffered, native, channel, whepRestart, tokenAwaited]);
  useEffect(() => {
    if (onFrames === null) return undefined;
    const timer = setInterval(() => onFrames(player.current?.frames() ?? video.current?.getVideoPlaybackQuality().totalVideoFrames ?? 0), BACKUP_POLL_MS);
    return () => clearInterval(timer);
  }, [onFrames]);
  useEffect(() => {
    const nativePlayer = player.current;
    if (nativePlayer === null || restarts === restartsSeen.current) return undefined;
    restartsSeen.current = restarts;
    void nativePlayer.restart().catch((error: unknown) => AppCommands.recordLog(VIDEO_LOG, `event=restart_refused reason="${String(error)}"`));
    return undefined;
  }, [restarts]);
  useEffect(() => {
    const nativePlayer = player.current;
    if (recordingFile !== null && nativePlayer !== null) {
      void nativePlayer.record(recordingFile).then(
        (outcome) => (outcome === 'recording' ? VideoCommands.reportRecording(true) : undefined),
        (error: unknown) => VideoCommands.reportRecordingFailed(String(error)),
      );
      return () =>
        void nativePlayer.record(null).then(
          (outcome) => (outcome === 'superseded' ? undefined : VideoCommands.reportRecording(false)),
          () => VideoCommands.reportRecording(false),
        );
    }
    const element = video.current;
    if (recordingFile === null || element === null) return undefined;
    const stream = pictureStream(element, buffered !== null);
    if (stream === null) {
      if (buffered !== null) void VideoCommands.reportRecordingFailed(BUFFERED_RECORDING_REFUSED);
      return undefined;
    }
    const stop = recordStream(stream, recordingFile, (recording) => createDocument(recording.name, recording.type, recording));
    void VideoCommands.reportRecording(true);
    return () => {
      stop();
      void VideoCommands.reportRecording(false);
    };
  }, [recordingFile, native, buffered]);
  return native !== null ? (
    <canvas ref={canvas} className={`block bg-black object-fill ${className ?? ''}`} />
  ) : (
    <video ref={video} muted playsInline autoPlay className={`block bg-black object-fill ${className ?? ''}`} />
  );
};

const NO_VIDEO_FULL_HEIGHT = 230;
const NO_VIDEO_FULL_WIDTH = 260;
export const NO_VIDEO_PILL_WIDTH = 180;
export const NO_VIDEO_PILL_HEIGHT = 48;
export const VIDEO_FIT_WIDTH = 0;
export const VIDEO_FIT_HEIGHT = 1;
export const VIDEO_FILL = 2;
export const VIDEO_NO_CROP = 3;
const GRID_FRACTIONS = 3;
const GRID_COLOUR = withAlpha(Color.White, 0.5);

export const videoAspect = (source: SourceSize | null, setting: number | null): number =>
  source !== null && source.width > 0 && source.height > 0 ? source.width / source.height : setting !== null && setting > 0 ? setting : 0.0;

export const videoContentSize = (width: number, height: number, aspect: number, fit: number): readonly [number, number] => {
  if (aspect === 0.0 || width <= 0 || height <= 0) return [width, height];
  const box = width / height;
  const shownWidth = fit === VIDEO_FIT_HEIGHT || (fit === VIDEO_FILL && box < aspect) || (fit === VIDEO_NO_CROP && box > aspect) ? height * aspect : width;
  const shownHeight = fit === VIDEO_FIT_WIDTH || (fit === VIDEO_FILL && box > aspect) || (fit === VIDEO_NO_CROP && box < aspect) ? width / aspect : height;
  return [shownWidth, shownHeight];
};

const VideoGrid = ({ className }: { className?: string }) => (
  <svg className={`pointer-events-none ${className ?? ''}`} aria-hidden>
    {Array.from({ length: GRID_FRACTIONS - 1 }, (_, index) => {
      const at = `${(index + 1) * 33}%`;
      return (
        <g key={index} stroke={GRID_COLOUR} strokeWidth={1}>
          <line x1={at} y1="0" x2={at} y2="100%" />
          <line x1="0" y1={at} x2="100%" y2={at} />
        </g>
      );
    })}
  </svg>
);
