export type Feed = { frames: number; movedAt: number | null };

export type BackupVideo = { main: Feed; backup: Feed; steadySince: number | null; standingIn: boolean };

export const MAIN_STALL_MS = 500;
export const BACKUP_ALIVE_MS = 1500;
export const MAIN_RETURN_MS = 3000;
export const BACKUP_POLL_MS = 100;

export const startingBackupVideo: BackupVideo = { main: { frames: 0, movedAt: null }, backup: { frames: 0, movedAt: null }, steadySince: null, standingIn: false };

const fed = (feed: Feed, frames: number, now: number): Feed => (frames > feed.frames ? { frames, movedAt: now } : frames < feed.frames ? { ...feed, frames } : feed);

const flowing = (feed: Feed, within: number, now: number): boolean => feed.movedAt !== null && now - feed.movedAt < within;

export const backupVideoStep = (before: BackupVideo, mainFrames: number, backupFrames: number, now: number): BackupVideo => {
  const main = fed(before.main, mainFrames, now);
  const backup = fed(before.backup, backupFrames, now);
  const mainFlowing = flowing(main, MAIN_STALL_MS, now);
  const backupFlowing = flowing(backup, BACKUP_ALIVE_MS, now);
  const steadySince = mainFlowing ? (before.steadySince ?? now) : null;
  const returned = steadySince !== null && (now - steadySince >= MAIN_RETURN_MS || !backupFlowing);
  return { main, backup, steadySince, standingIn: before.standingIn ? !returned : !mainFlowing && backupFlowing };
};
