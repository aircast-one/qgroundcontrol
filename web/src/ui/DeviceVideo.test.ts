import { describe, expect, it } from 'vitest';
import { parseVideo } from '@/ui/DeviceVideo';

const served = {
  radio: { status: { level: 0, text: 'on air' }, channel: '165', region: 'BO', txPower: '', details: 'UDP 5602' },
  sharing: { status: { level: 3, text: 'off' }, needsCloud: true },
  engineering: { title: 'Engineering', href: '/settings/engineering', icon: 'server', summary: 'mediamtx' },
};

describe('DeviceVideoTest', () => {
  it('reads the video page the device serves', () => {
    const view = parseVideo(served);
    expect(view?.radio).toEqual({ status: { level: 0, text: 'on air' }, channel: '165', region: 'BO', txPower: '', details: 'UDP 5602' });
    expect(view?.sharing).toEqual({ status: { level: 3, text: 'off' }, on: false, needsCloud: true });
    expect(view?.engineering).toEqual({ title: 'Engineering', href: '/settings/engineering', summary: 'mediamtx' });
  });

  it('reads sharing that is on and treats missing flags as off', () => {
    expect(parseVideo({ ...served, sharing: { status: { level: 0, text: 'on' }, on: true } })?.sharing).toMatchObject({ on: true, needsCloud: false });
    expect(parseVideo({ ...served, sharing: {} })?.sharing).toMatchObject({ on: false, needsCloud: false });
  });

  it('a device with no radio has no radio card', () => {
    expect(parseVideo({ ...served, radio: undefined })?.radio).toBeNull();
    expect(parseVideo({ radio: served.radio })).toBeNull();
  });

});
