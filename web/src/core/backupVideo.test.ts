import { expect, test } from 'vitest';
import { BACKUP_POLL_MS, MAIN_RETURN_MS, MAIN_STALL_MS, type BackupVideo, backupVideoStep, startingBackupVideo } from './backupVideo';

type Played = { state: BackupVideo; main: number; backup: number; at: number };

const played = (from: Played, ms: number, mainPlays: boolean, backupPlays: boolean): Played =>
  Array.from({ length: ms / BACKUP_POLL_MS }).reduce<Played>((so) => {
    const next = { main: so.main + (mainPlays ? 1 : 0), backup: so.backup + (backupPlays ? 1 : 0), at: so.at + BACKUP_POLL_MS };
    return { ...next, state: backupVideoStep(so.state, next.main, next.backup, next.at) };
  }, from);

const start: Played = { state: startingBackupVideo, main: 0, backup: 0, at: 0 };

test('the backup takes the screen half a second after the main picture stops and gives it back once the main has held for three seconds', () => {
  const both = played(start, 2000, true, true);
  expect(both.state.standingIn).toBe(false);
  const justQuiet = played(both, MAIN_STALL_MS - BACKUP_POLL_MS, false, true);
  expect(justQuiet.state.standingIn).toBe(false);
  const lost = played(justQuiet, 2 * BACKUP_POLL_MS, false, true);
  expect(lost.state.standingIn).toBe(true);
  const back = played(lost, MAIN_RETURN_MS - BACKUP_POLL_MS, true, true);
  expect(back.state.standingIn).toBe(true);
  expect(played(back, 2 * BACKUP_POLL_MS, true, true).state.standingIn).toBe(false);
});

test('a main picture that flickers back for a moment does not take the screen from the backup', () => {
  const lost = played(played(start, 1000, true, true), 1000, false, true);
  const flicker = played(played(lost, 1000, true, true), 1000, false, true);
  expect(flicker.state.standingIn).toBe(true);
});

test('with no backup picture the main stays on screen through a gap', () => {
  expect(played(played(start, 1000, true, false), 5000, false, false).state.standingIn).toBe(false);
});

test('a backup that dies while standing in hands the screen straight back to a main that plays', () => {
  const lost = played(played(start, 1000, true, true), 1000, false, true);
  expect(played(lost, 2000, true, false).state.standingIn).toBe(false);
});

test('a main player that restarts and counts from zero again is not taken for a moving picture', () => {
  const lost = played(played(start, 1000, true, true), 1000, false, true);
  const restarted = { ...lost, main: 0 };
  expect(played(restarted, 4000, false, true).state.standingIn).toBe(true);
});
