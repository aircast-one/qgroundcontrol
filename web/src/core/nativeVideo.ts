import { Channel, invoke } from '@tauri-apps/api/core';
import { AppCommands } from '@/bridge/BridgeCommands';
import { sendCommand } from './desktopCommands';
import type { WhepCounters, PlaybackReport, WhepStats } from './whep';

export type NativeMessage =
  | { kind: 'config'; codec: string }
  | { kind: 'frame'; key: boolean; sentMs: number; packets: number; lost: number; data: Uint8Array }
  | { kind: 'ended'; reason: string }
  | { kind: 'recordingStopped'; reason: string };

export type RecordOutcome = 'recording' | 'stopped' | 'superseded';

export type NativePlayer = { stop: () => void; frames: () => number; restart: () => Promise<void>; record: (file: string | null) => Promise<RecordOutcome> };

export type Playback = { config: VideoDecoderConfig | null; keyed: boolean; error: string };

export type PlaybackStep =
  | { kind: 'configure'; config: VideoDecoderConfig }
  | { kind: 'decode'; key: boolean; data: Uint8Array }
  | { kind: 'skip' }
  | { kind: 'recordingStopped'; reason: string }
  | { kind: 'none' };

export type Decoding = { playback: Playback; failures: number };

export type DecoderEvent = { kind: 'decoded' } | { kind: 'failed'; reason: string } | { kind: 'restarted' };

type FrameSize = { width: number; height: number };

export type NativeTransport = 'udp' | 'tcp';

export type NativeCounters = { frames: number; keyframes: number; packets: number; lost: number; bytes: number; decoded: number; skipped: number; errors: number; jitterMs: number; reports: number; at: number };

export type NativeLog = { event: string; stream: number | null; transport: NativeTransport; since: NativeCounters; now: NativeCounters; keyAt: number | null; queued: number };

const CONFIG = 0;
const FRAME = 1;
const ENDED = 2;
const RECORDING_STOPPED = 3;
const FRAME_HEADER = 14;
const REPORT_MS = 500;
const LOG_MS = 10_000;
export const VIDEO_LOG = 'desktop.video';
const MAX_DECODER_FAILURES = 5;
const ENDED_WITHOUT_REASON = 'The camera ended the stream.';
const NOT_RECORDING: FrameSize = { width: 0, height: 0 };
const NOT_OPENED = 'The stream did not open.';

const text = (bytes: Uint8Array): string => new TextDecoder().decode(bytes);

export const nativeMessage = (buffer: ArrayBuffer): NativeMessage | null => {
  const view = new DataView(buffer);
  const kind = view.getUint8(0);
  if (kind === CONFIG) return { kind: 'config', codec: text(new Uint8Array(buffer, 1)) };
  if (kind === FRAME) return { kind: 'frame', key: view.getUint8(1) === 1, sentMs: view.getFloat64(2), packets: view.getUint16(10), lost: view.getUint16(12), data: new Uint8Array(buffer, FRAME_HEADER) };
  if (kind === ENDED) return { kind: 'ended', reason: text(new Uint8Array(buffer, 1)) };
  if (kind === RECORDING_STOPPED) return { kind: 'recordingStopped', reason: text(new Uint8Array(buffer, 1)) };
  return null;
};

export const playsNatively = (uri: string): boolean => /^(rtspt?|udp|udp265|mpegts|tcp):\/\//.test(uri);

export const nativeTransport = (uri: string): NativeTransport => (/^(rtspt|tcp):\/\//.test(uri) ? 'tcp' : 'udp');

export const startingPlayback: Playback = { config: null, keyed: false, error: '' };

export const playbackStep = (playback: Playback, message: NativeMessage, configured: boolean): readonly [Playback, PlaybackStep] => {
  switch (message.kind) {
    case 'config': {
      const config: VideoDecoderConfig = { codec: message.codec, optimizeForLatency: true };
      return [{ ...playback, config, keyed: false }, { kind: 'configure', config }];
    }
    case 'frame':
      return configured && (playback.keyed || message.key) ? [{ ...playback, keyed: true }, { kind: 'decode', key: message.key, data: message.data }] : [playback, { kind: 'skip' }];
    case 'ended':
      return [{ ...playback, error: message.reason || ENDED_WITHOUT_REASON }, { kind: 'none' }];
    case 'recordingStopped':
      return [playback, { kind: 'recordingStopped', reason: message.reason }];
  }
};

export const decoderStep = (decoding: Decoding, event: DecoderEvent): readonly [Decoding, boolean] => {
  switch (event.kind) {
    case 'decoded':
      return [{ ...decoding, failures: 0 }, false];
    case 'restarted':
      return [{ playback: { ...decoding.playback, keyed: false, error: '' }, failures: 0 }, true];
    case 'failed': {
      const failures = decoding.failures + 1;
      const givenUp = failures > MAX_DECODER_FAILURES;
      return [{ playback: { ...decoding.playback, keyed: false, error: givenUp ? event.reason : decoding.playback.error }, failures }, !givenUp];
    }
  }
};

export const recordOutcome = (file: string | null, request: number, latest: number, playing: boolean): RecordOutcome =>
  request !== latest ? 'superseded' : file === null || !playing ? 'stopped' : 'recording';

export const arrivalJitterMs = (arrivals: readonly number[]): number => {
  const gaps = arrivals.slice(1).map((at, index) => at - arrivals[index]!);
  const mean = gaps.reduce((sum, gap) => sum + gap, 0) / Math.max(gaps.length, 1);
  return gaps.length === 0 ? 0 : Math.round(gaps.reduce((sum, gap) => sum + Math.abs(gap - mean), 0) / gaps.length);
};

export const nativeStats = (before: WhepCounters, now: WhepCounters, decoded: number, arrivals: readonly number[]): WhepStats => {
  const elapsedMs = Math.max(now.at - before.at, 1);
  const lost = now.lost - before.lost;
  const received = now.received - before.received;
  return {
    fps: Math.round((decoded * 1000) / elapsedMs),
    kbps: Math.round(((now.bytes - before.bytes) * 8) / elapsedMs),
    jitterMs: arrivalJitterMs(arrivals),
    lossPercent: received > 0 ? (100 * lost) / (lost + received) : null,
    lostPerSecond: (1000 * lost) / elapsedMs,
    skippedPerSecond: (1000 * (now.dropped - before.dropped)) / elapsedMs,
    counters: now,
  };
};

export const nativeLogLine = ({ event, stream, transport, since, now, keyAt, queued }: NativeLog): string => {
  const change = (counter: keyof NativeCounters): number => now[counter] - since[counter];
  const elapsedMs = Math.max(change('at'), 1);
  const counted = change('packets');
  return [
    `event=${event}`,
    `stream=${stream ?? 'none'}`,
    `transport=${transport}`,
    `seconds=${(elapsedMs / 1000).toFixed(1)}`,
    `frames=${change('frames')}`,
    `keyframes=${change('keyframes')}`,
    `packets=${change('frames') > 0 && counted === 0 ? 'unknown' : counted}`,
    `lost=${change('lost')}`,
    `kbps=${Math.round((change('bytes') * 8) / elapsedMs)}`,
    `jitter_ms=${Math.round(change('jitterMs') / Math.max(change('reports'), 1))}`,
    `decoded=${change('decoded')}`,
    `skipped=${change('skipped')}`,
    `decoder_errors=${change('errors')}`,
    `queued=${queued}`,
    `since_keyframe_ms=${keyAt === null ? 'none' : Math.round(now.at - keyAt)}`,
  ].join(' ');
};

export const playNative = (canvas: HTMLCanvasElement, uri: string, report: (reading: PlaybackReport) => void, recordingStopped: (reason: string) => void): NativePlayer => {
  const context = canvas.getContext('2d');
  const session = { id: null as number | null, closed: false, frames: 0, failures: 0, first: true, playback: startingPlayback, size: null as FrameSize | null, requests: 0 };
  const totals = { bytes: 0, lost: 0, received: 0, dropped: 0, arrivals: [] as number[], reported: { bytes: 0, lost: 0, received: 0, dropped: 0, at: performance.now() } as WhepCounters, reportedFrames: 0 };
  const transport = nativeTransport(uri);
  const tally = { frames: 0, keyframes: 0, errors: 0, jitterMs: 0, reports: 0, keyAt: null as number | null };
  const counters = (): NativeCounters => ({ frames: tally.frames, keyframes: tally.keyframes, packets: totals.received, lost: totals.lost, bytes: totals.bytes, decoded: session.frames, skipped: totals.dropped, errors: tally.errors, jitterMs: tally.jitterMs, reports: tally.reports, at: performance.now() });
  const logged = { since: counters() };
  const sizing: { resolve: (size: FrameSize) => void; reject: (reason: Error) => void } = { resolve: () => undefined, reject: () => undefined };
  const firstFrame = new Promise<FrameSize>((resolve, reject) => Object.assign(sizing, { resolve, reject }));
  firstFrame.catch(() => undefined);
  const output = (frame: VideoFrame) => {
    if (canvas.width !== frame.displayWidth) canvas.width = frame.displayWidth;
    if (canvas.height !== frame.displayHeight) canvas.height = frame.displayHeight;
    context?.drawImage(frame, 0, 0);
    session.size = { width: frame.displayWidth, height: frame.displayHeight };
    sizing.resolve(session.size);
    frame.close();
    session.frames += 1;
    decoderEvent({ kind: 'decoded' });
  };
  const fresh = (): VideoDecoder => {
    const made = new VideoDecoder({ output, error: (error) => recover(error.message) });
    if (session.playback.config !== null) made.configure(session.playback.config);
    return made;
  };
  const decoders = { current: fresh() };
  const decoderEvent = (event: DecoderEvent) => {
    const [decoding, rebuild] = decoderStep({ playback: session.playback, failures: session.failures }, event);
    session.playback = decoding.playback;
    session.failures = decoding.failures;
    if (!rebuild) return;
    if (decoders.current.state !== 'closed') decoders.current.close();
    decoders.current = fresh();
  };
  const recover = (reason: string) => {
    if (session.closed) return;
    tally.errors += 1;
    decoderEvent({ kind: 'failed', reason });
  };
  const apply = (decoder: VideoDecoder, step: PlaybackStep) => {
    if (step.kind === 'configure' && decoder.state !== 'closed') decoder.configure(step.config);
    else if (step.kind === 'decode') decoder.decode(new EncodedVideoChunk({ type: step.key ? 'key' : 'delta', timestamp: Math.round(performance.now() * 1000), data: step.data }));
    else if (step.kind === 'skip') totals.dropped += 1;
    else if (step.kind === 'recordingStopped') recordingStopped(step.reason);
  };
  const frames = new Channel<ArrayBuffer>((buffer) => {
    const message = nativeMessage(buffer);
    const decoder = decoders.current;
    if (message === null) return;
    if (message.kind === 'frame') {
      totals.bytes += message.data.length;
      totals.received += message.packets;
      totals.lost += message.lost;
      totals.arrivals = [...totals.arrivals, performance.now()];
      tally.frames += 1;
      tally.keyframes += message.key ? 1 : 0;
      tally.keyAt = message.key ? performance.now() : tally.keyAt;
    }
    const [playback, step] = playbackStep(session.playback, message, decoder.state === 'configured');
    session.playback = playback;
    apply(decoder, step);
  });
  const opened = invoke<number>('video_open', { url: uri, frames }).then(
    (id) => {
      session.id = id;
      if (session.closed) sendCommand('video_close', { id });
      return id;
    },
    (error: unknown) => {
      session.playback = { ...session.playback, error: error instanceof Error ? error.message : String(error) };
      return null;
    },
  );
  const timer = setInterval(() => {
    const now: WhepCounters = { bytes: totals.bytes, lost: totals.lost, received: totals.received, dropped: totals.dropped, at: performance.now() };
    const stats = nativeStats(totals.reported, now, session.frames - totals.reportedFrames, totals.arrivals);
    totals.reported = now;
    totals.reportedFrames = session.frames;
    totals.arrivals = totals.arrivals.slice(-1);
    tally.jitterMs += stats.jitterMs;
    tally.reports += 1;
    report({ running: session.frames > 0 && session.playback.error === '', frames: session.frames, width: canvas.width, height: canvas.height, error: session.playback.error, restarted: session.first, stats });
    session.first = false;
  }, REPORT_MS);
  const logStats = (event: string) => {
    const now = counters();
    void AppCommands.recordLog(VIDEO_LOG, nativeLogLine({ event, stream: session.id, transport, since: logged.since, now, keyAt: tally.keyAt, queued: decoders.current.decodeQueueSize })).catch(() => false);
    logged.since = now;
  };
  const logTimer = setInterval(() => logStats('playback_stats'), LOG_MS);
  return {
    frames: () => session.frames,
    stop: () => {
      session.closed = true;
      clearInterval(timer);
      clearInterval(logTimer);
      logStats('playback_stopped');
      sizing.reject(new Error('The stream stopped before its first frame.'));
      if (session.id !== null) sendCommand('video_close', { id: session.id });
      if (decoders.current.state !== 'closed') decoders.current.close();
    },
    restart: async () => {
      const id = await opened;
      if (id === null || session.closed) return;
      decoderEvent({ kind: 'restarted' });
      session.first = true;
      await invoke('video_restart', { id });
    },
    record: async (file) => {
      session.requests += 1;
      const request = session.requests;
      const id = await opened;
      if (id === null) throw new Error(session.playback.error || NOT_OPENED);
      const size = file === null ? NOT_RECORDING : (session.size ?? (await firstFrame.catch(() => null)));
      const playing = size !== null && !session.closed;
      const outcome = recordOutcome(file, request, session.requests, playing);
      if (outcome === 'superseded' || !playing) return outcome;
      await invoke('video_record', { id, file, width: size.width, height: size.height });
      return outcome;
    },
  };
};
