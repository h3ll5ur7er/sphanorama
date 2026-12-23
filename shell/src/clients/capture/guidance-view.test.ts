import { beforeEach, describe, expect, it, vi } from 'vitest';
import type { CaptureGuidance, NodeId } from '../../../../contracts/ts/contracts';
import { covering, guidance, LEVEL, planOf } from './fakes';
import { createGuidanceView } from './guidance-view';

const CONE = 4;
const DONE = { nodesSatisfied: 2, nodesTotal: 5 };

function rig() {
  document.body.innerHTML = `
    <video id="viewfinder"></video>
    <svg><circle id="reticle"></circle><g id="horizon"></g></svg>
    <div id="cells"></div>
    <div id="arrow" hidden><svg></svg><span class="arrow-away"></span></div>
    <p id="aim-off"></p><p id="line"></p>`;
  const el = <T extends Element = HTMLElement>(id: string) => document.getElementById(id) as unknown as T;
  let nowMs = 0;
  const ui = {
    line: el('line'),
    aimOff: el('aim-off'),
    reticle: el('reticle'),
    horizon: el('horizon'),
    cells: el('cells'),
    arrow: el('arrow'),
    picture: el<HTMLVideoElement>('viewfinder'),
  };
  const view = createGuidanceView(ui, () => nowMs);
  return {
    ui,
    view,
    wait: (ms: number) => {
      nowMs += ms;
    },
    line: () => ui.line.textContent,
    ring: () => ({ r: ui.reticle.getAttribute('r'), locked: ui.reticle.classList.contains('locked') }),
    horizon: () => ui.horizon.getAttribute('transform'),
    rings: () => ui.cells.querySelectorAll('.cell-ring:not([hidden])').length,
    show: (over: Partial<CaptureGuidance> = {}, asked: NodeId[] = []) =>
      view.guide(guidance(over), CONE, DONE, asked),
  };
}

let r: ReturnType<typeof rig>;
beforeEach(() => {
  r = rig();
});

describe('the circle and the horizon', () => {
  it('closes on the target and turns with the hand', () => {
    r.show({ angularErrorDeg: 1, rollErrorDeg: 10 });
    expect(r.ring()).toEqual({ r: '7.0', locked: true });
    expect(r.horizon()).toBe('rotate(-10.0 50 50)');
    r.show({ angularErrorDeg: 30 });
    expect(r.ring().locked).toBe(false);
  });

  it('claims no aim and no tilt before a pose was measured', () => {
    // Both are then measured from an attitude nobody estimated, and zero looks like perfect aim.
    r.show({ aimKnown: false, angularErrorDeg: 0, rollErrorDeg: 25 });
    expect(r.ring()).toEqual({ r: '44.0', locked: false });
    expect(r.horizon()).toBe('rotate(0.0 50 50)');
  });

  it('takes the short way round when the phone rolls past upside down', () => {
    r.show({ rollErrorDeg: 179 });
    r.show({ rollErrorDeg: -179 });
    expect(r.horizon()).toBe('rotate(-181.0 50 50)');
  });
});

describe('the line beside the circle', () => {
  it('keeps the angle out of the line, which a screen reader reads out on every change', () => {
    r.show({ action: 'Seek', angularErrorDeg: 12 });
    const line = r.line();
    expect(r.ui.aimOff.textContent).toBe('12° off');
    const written = vi.spyOn(r.ui.line, 'textContent', 'set');
    for (const angularErrorDeg of [11, 10, 9, 8]) r.show({ action: 'Seek', angularErrorDeg });
    expect(r.ui.aimOff.textContent).toBe('8° off');
    expect(r.line()).toBe(line);
    expect(written).not.toHaveBeenCalled();
  });

  it('holds what was said long enough to read it, while the circle goes on moving', () => {
    r.view.say('capturing without focus lock');
    r.show({ action: 'Firing', angularErrorDeg: 1 });
    r.wait(1000);
    r.show({ action: 'Seek', angularErrorDeg: 30 });
    expect(r.line()).toBe('capturing without focus lock');
    expect(r.ring().locked).toBe(false);
    r.wait(300);
    r.show({ action: 'Seek' });
    expect(r.line()).toMatch(/^cell 1/);
  });

  it('shows news at once, and holds that too', () => {
    // A cell is done on one tick only, so a held line that kept it out would have deleted it.
    r.view.say('capturing without focus lock');
    r.show({ action: 'CellDone' });
    expect(r.line()).toMatch(/captured/);
    r.wait(50);
    r.show({ action: 'Seek' });
    expect(r.line()).toMatch(/captured/);
  });

  it('leaves a note about the camera long enough to be read too', () => {
    r.show({ action: 'Seek', cameraStillLocked: true });
    expect(r.line()).toMatch(/still locked/);
    r.wait(50);
    r.show({ action: 'Seek' });
    expect(r.line()).toMatch(/still locked/);
    r.wait(1200);
    r.show({ action: 'Seek' });
    expect(r.line()).toBe('cell 1 · 2/5 done');
  });

  it('names a cell that was asked for again', () => {
    r.show({ action: 'Seek' }, [1 as NodeId]);
    expect(r.line()).toBe('retake cell 1 · 2/5 done');
  });

  it('starts a new session with no line held over', () => {
    r.view.say('the camera was taken away — not capturing');
    r.view.begin();
    r.show({ action: 'HoldStill' });
    expect(r.line()).toMatch(/hold still/);
  });
});

describe('what is said, beside the line', () => {
  const told = () => ({
    action: r.ui.line.getAttribute('data-action'),
    cell: r.ui.line.getAttribute('data-cell'),
  });

  it('is the action and the cell of the line that is up, for as long as it is', () => {
    r.show({ action: 'HoldStill' });
    expect(told()).toEqual({ action: 'HoldStill', cell: '1' });
    r.show({ action: 'CellDone' });
    r.show({ action: 'Seek', targetNode: 2 as NodeId });
    expect(told()).toEqual({ action: 'CellDone', cell: '1' });
    r.wait(1200);
    r.show({ action: 'Seek', targetNode: 2 as NodeId });
    expect(told()).toEqual({ action: 'Seek', cell: '2' });
  });

  it('is nothing under a line that is not guidance', () => {
    r.show({ action: 'HoldStill' });
    r.view.say('capturing without focus lock');
    expect(told()).toEqual({ action: '', cell: '' });
  });
});

describe('a phone held still', () => {
  it('leaves the page alone, though every reading is drawn', () => {
    // The browser lays the page out again for a value that is already there.
    const plan = planOf(1, 2);
    plan.nodes[1].targetOrientation = { w: 0, x: 0, y: 1, z: 0 };
    const tick = (over: Partial<CaptureGuidance> = {}, holding = 0) => {
      r.show(over);
      r.view.markers({
        plan,
        coverage: covering(plan, 1),
        attitude: LEVEL,
        targetNode: 1 as NodeId,
        holding,
        asked: [],
      });
    };
    const wrote = (during: () => void) => {
      const watch = new MutationObserver(() => {});
      watch.observe(document.body, { attributes: true, childList: true, characterData: true, subtree: true });
      during();
      return watch
        .takeRecords()
        .map(
          ({ target, attributeName }) =>
            `${(target as Element).id || (target as Element).className.toString()} ${attributeName ?? 'text'}`,
        );
    };
    tick();
    expect(r.rings()).toBe(1);
    expect(r.ui.arrow.hidden).toBe(false);
    expect(wrote(() => tick())).toEqual([]);
    expect(wrote(() => tick({ rollErrorDeg: 5 }))).toEqual(['horizon transform']);
    r.view.clear();
    expect(wrote(() => r.view.clear())).toEqual([]);
    expect(wrote(() => tick())).not.toEqual([]);
    expect(r.rings()).toBe(1);
  });
});

describe('the markers', () => {
  const plan = planOf(1);
  const sighted = {
    plan,
    coverage: covering(plan),
    attitude: LEVEL,
    targetNode: 1 as NodeId,
    holding: 0,
    asked: [],
  };

  it('keep the arrow on one cell while the camera stays in one that is done', () => {
    // Cells 2 and 3 are as near to cell 1 as each other, on either side of it.
    const turned = (deg: number) => {
      const half = (deg * Math.PI) / 360;
      return { w: Math.cos(half), x: 0, y: Math.sin(half), z: 0 };
    };
    const ring = planOf(1, 2, 3);
    ring.nodes[1].targetOrientation = turned(60);
    ring.nodes[2].targetOrientation = turned(-60);
    const show = (deg: number, targetNode: number, ...done: number[]) => {
      r.view.markers({
        plan: ring,
        coverage: covering(ring, ...done),
        attitude: turned(deg),
        targetNode: targetNode as NodeId,
        holding: 0,
        asked,
      });
      return r.ui.arrow.querySelector('svg')!.style.transform;
    };
    let asked: NodeId[] = [];
    const [left, right] = ['rotate(270.0deg)', 'rotate(90.0deg)'];
    expect(show(0.2, 1, 1)).toBe(left);
    expect(show(-0.2, 1, 1), 'a trembling hand turned it round').toBe(left);
    expect(show(-0.2, 1, 1, 2), 'the cell it pointed at was shot').toBe(right);

    // Another cell in the circle, and the choice is a new one.
    show(60, 2, 1, 2);
    expect(show(0.2, 1, 1)).toBe(left);

    asked = [3 as NodeId];
    expect(show(0.2, 1, 1), 'the other was asked for again').toBe(right);
  });

  it('are taken down with the circle and the horizon when there is no pose', () => {
    r.view.markers(sighted);
    r.show({ angularErrorDeg: 0, rollErrorDeg: 30 });
    expect(r.rings()).toBe(1);
    r.view.clear();
    expect(r.rings()).toBe(0);
    expect(r.ui.arrow.hidden).toBe(true);
    expect(r.ring()).toEqual({ r: '44.0', locked: false });
    expect(r.horizon()).toBe('rotate(0 50 50)');
  });
});
