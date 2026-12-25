// sculpts the bone icon as signed distance fields and meshes it. the "bold" cut is for small sizes.
// the triangle and the outline of the tooth come from the jellyfin logo (CC BY-SA 4.0).
// usage: bun shapes.ts <logo.svg> <outdir> [bold]
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";

const [svgFile, out, cut] = process.argv.slice(2);
const BOLD = cut === "bold";
const CELL = 0.3;
mkdirSync(out, { recursive: true });

type P = [number, number];
type Field = (x: number, y: number, z: number, i: number) => number;

function outline(d: string): P[][] {
  const tok = d.match(/[a-zA-Z]|-?(?:\d+\.\d*|\.\d+|\d+)(?:e-?\d+)?/g)!;
  const polys: P[][] = [];
  let cur: P[] = [];
  let i = 0, cmd = "", x = 0, y = 0, sx = 0, sy = 0, cx = 0, cy = 0;
  const num = () => Number(tok[i++]);
  while (i < tok.length) {
    if (/[a-zA-Z]/.test(tok[i])) cmd = tok[i++];
    const rel = cmd === cmd.toLowerCase();
    const ox = rel ? x : 0, oy = rel ? y : 0;
    switch (cmd.toLowerCase()) {
      case "m":
        x = ox + num(); y = oy + num(); sx = x; sy = y; cx = x; cy = y;
        cur = [[x, y]]; polys.push(cur); cmd = rel ? "l" : "L"; break;
      case "l": x = ox + num(); y = oy + num(); cur.push([x, y]); cx = x; cy = y; break;
      case "h": x = ox + num(); cur.push([x, y]); cx = x; cy = y; break;
      case "v": y = oy + num(); cur.push([x, y]); cx = x; cy = y; break;
      case "z": x = sx; y = sy; cx = x; cy = y; break;
      case "c": case "s": {
        const smooth = cmd.toLowerCase() === "s";
        const ax = smooth ? 2 * x - cx : ox + num(), ay = smooth ? 2 * y - cy : oy + num();
        const bx = ox + num(), by = oy + num(), ex = ox + num(), ey = oy + num();
        for (let k = 1; k <= 24; k++) {
          const t = k / 24, u = 1 - t;
          cur.push([u*u*u*x + 3*u*u*t*ax + 3*u*t*t*bx + t*t*t*ex, u*u*u*y + 3*u*u*t*ay + 3*u*t*t*by + t*t*t*ey]);
        }
        cx = bx; cy = by; x = ex; y = ey; break;
      }
      default: throw new Error(`path command ${cmd}`);
    }
  }
  return polys;
}

const paths = [...readFileSync(svgFile, "utf8").matchAll(/<path fill="url\(#a\)"[^>]*? d="([^"]+)"/g)].map((m) => m[1]);
if (paths.length !== 2) throw new Error("expected the two parts of the mark");

const lo = [-16, -14, -13], hi = [89, 108, 13];
const n = lo.map((l, a) => Math.ceil((hi[a] - l) / CELL) + 1);

function grid2d(ps: P[][]) {
  const g = new Float32Array(n[0] * n[1]);
  for (let j = 0; j < n[1]; j++) for (let i = 0; i < n[0]; i++) {
    const x = lo[0] + i * CELL, y = lo[1] + j * CELL;
    let best = 1e9, inside = false;
    for (const p of ps) for (let k = 0, q = p.length - 1; k < p.length; q = k++) {
      const [ax, ay] = p[q], [bx, by] = p[k];
      const ex = bx - ax, ey = by - ay, wx = x - ax, wy = y - ay, l = ex * ex + ey * ey;
      const t = l ? Math.max(0, Math.min(1, (wx * ex + wy * ey) / l)) : 0;
      const dx = wx - ex * t, dy = wy - ey * t;
      best = Math.min(best, dx * dx + dy * dy);
      if (ay > y !== by > y && x < (ex * (y - ay)) / ey + ax) inside = !inside;
    }
    g[j * n[0] + i] = Math.sqrt(best) * (inside ? -1 : 1);
  }
  return g;
}
const heart2 = grid2d(outline(paths[0]));

const smin = (a: number, b: number, k: number) => { const h = Math.max(k - Math.abs(a - b), 0) / k; return Math.min(a, b) - h * h * k * 0.25; };
const smax = (a: number, b: number, k: number) => -smin(-a, -b, k);
const lerp = (a: number, b: number, t: number) => a + (b - a) * Math.max(0, Math.min(1, t));

// a run of liquid: thin neck, heavy rounded tip. y grows downwards, as in the svg.
type Drip = { x: number; from: number; to: number; w: number; slant?: number };
function drip2(d: Drip, x: number, y: number, z: number) {
  const tip = d.w * 1.35, end = d.to - tip;
  const yy = Math.max(d.from, Math.min(end, y));
  const s = (yy - d.from) / (end - d.from);
  const r = s < 0.55 ? lerp(d.w * 1.25, d.w * 0.8, s / 0.55) : lerp(d.w * 0.8, tip, ((s - 0.55) / 0.45) ** 1.6);
  const cx = d.x + (d.slant ?? 0) * (yy - d.from);
  return Math.hypot(x - cx, y - yy, z) - r;
}
const drop = (cx: number, cy: number, r: number, x: number, y: number, z: number) => {
  // teardrop: the radius narrows towards the top
  const up = Math.max(0, cy - y) / r;
  return Math.hypot((x - cx) * (1 + up * 0.55), (y - cy) * (up ? 0.62 : 1), z * (1 + up * 0.55)) - r;
};

// the mark rebuilt from three long bones, woven so each lies over one neighbour and under the other
type V3 = [number, number, number];
const CORNERS: P[] = [[36.4, 7], [67, 61.5], [5.8, 61.5]];
const BONES = CORNERS.map((a, k) => {
  const b = CORNERS[(k + 1) % 3];
  const dx = b[0] - a[0], dy = b[1] - a[1], l = Math.hypot(dx, dy), ux = dx / l, uy = dy / l;
  const line: V3[] = [];
  for (let s = 0; s <= 14; s++) {
    const t = s / 14, bow = 3.4 * 4 * t * (1 - t);
    line.push([a[0] + dx * t + uy * bow, a[1] + dy * t - ux * bow, lerp(3.9, -3.9, t)]);
  }
  const knobs = [0, 1].flatMap((e) => [-1, 1].map((side) => {
    const p = e ? b : a, along = e ? 2.2 : -2.2;
    return [p[0] + ux * along - uy * side * 3.9, p[1] + uy * along + ux * side * 3.9, e ? -3.9 : 3.9, side * (e ? -1 : 1) > 0 ? 4.9 : 4.3];
  }));
  return { line, knobs };
});
function bone(b: (typeof BONES)[number], x: number, y: number, z: number) {
  let d = 1e9;
  for (let s = 1; s < b.line.length; s++) {
    const p = b.line[s - 1], q = b.line[s];
    const e = [q[0] - p[0], q[1] - p[1], q[2] - p[2]], w = [x - p[0], y - p[1], z - p[2]];
    const t = Math.max(0, Math.min(1, (w[0] * e[0] + w[1] * e[1] + w[2] * e[2]) / (e[0] ** 2 + e[1] ** 2 + e[2] ** 2)));
    const along = Math.abs(((s - 1 + t) / 14) * 2 - 1);
    d = Math.min(d, Math.hypot(w[0] - e[0] * t, w[1] - e[1] * t, w[2] - e[2] * t) - ((BOLD ? 5.4 : 3.5) + 1.5 * along ** 3));
  }
  for (const k of b.knobs) d = smin(d, Math.hypot(x - k[0], y - k[1], z - k[2]) - k[3] - (BOLD ? 1.1 : 0), 3);
  return d;
}
const chips = (x: number, y: number, z: number) => 0.16 * Math.sin(x * 0.7 + y * 0.31) * Math.sin(y * 0.53 - z * 0.6 + 1);
const frame: Field = (x, y, z) => { let d = 1e9; for (const b of BONES) d = smin(d, bone(b, x, y, z), 0.7); return d + chips(x, y, z); };
const tooth: Field = (x, y, z, i) => {
  const notch = Math.hypot((x - 36.4) / 1.25, y - 55) - 6.6;
  const flat = smax(heart2[i] - 1.6, -notch, 2.5);
  const thick = 1.2 + 4.6 * Math.sqrt(Math.max(0, Math.min(1, -flat / 8)));
  return smax(flat, Math.abs(z) - thick, 1.6) * 0.8;
};
const BRUNS: Drip[] = [
  { x: 29.5, from: 17, to: 47, w: 2.1, slant: -0.52 }, { x: 33, from: 17, to: 34, w: 1.6, slant: -0.5 },
  { x: 40.5, from: 17, to: 37, w: 1.7, slant: 0.5 }, { x: 44, from: 17, to: 52, w: 2.2, slant: 0.52 },
];
const BHANG: Drip[] = BOLD
  ? [{ x: 8, from: 66, to: 82, w: 3.2 }, { x: 28, from: 67, to: 94, w: 4 }, { x: 50, from: 67, to: 87, w: 3.6 }]
  : [
    { x: 6.5, from: 66, to: 82, w: 2.2 }, { x: 18, from: 67, to: 79, w: 1.8 }, { x: 28, from: 67, to: 95, w: 2.8 },
    { x: 40, from: 67, to: 80, w: 1.9 }, { x: 51, from: 67, to: 89, w: 2.5 }, { x: 66, from: 66, to: 80, w: 2.1 },
  ];
const boneBlood: Field = (x, y, z, i) => {
  const f = frame(x, y, z, i);
  let edge = y - (18 + 1.4 * Math.sin(x * 0.5));
  for (const d of BRUNS) edge = smin(edge, drip2(d, x, y, 0), 3.5);
  const top = smax(f - 1.1, edge, 2.2);
  let low = smax(f - 1.1, 64 + 1.6 * Math.sin(x * 0.36 + 0.6) - y, 2.2);
  for (const h of BHANG) low = smin(low, drip2(h, x, y, z), 4);
  // the tooth has bitten something
  const t = smax(tooth(x, y, z, i) - 0.8, y - (34 + 1.2 * Math.sin(x * 0.8)), 1.6);
  const run = smax(tooth(x, y, z, i) - 0.9, drip2({ x: 37.6, from: 31, to: 44, w: 1.5 }, x, y, 0), 1.6);
  const hole = drip2({ x: 36.4, from: 12, to: 24.5, w: 1.6 }, x, y, z - 2);
  const body = Math.min(top, low, smin(t, run, 2));
  return BOLD ? body : Math.min(body, smin(top, hole, 3), drop(28, 102, 2.3, x, y, z));
};
function mesh(name: string, f: Field) {
  const [nx, ny, nz] = n;
  const v = new Float32Array(nx * ny * nz);
  for (let k = 0, o = 0; k < nz; k++) for (let j = 0, i = 0; j < ny; j++) for (let c = 0; c < nx; c++, i++, o++)
    v[o] = f(lo[0] + c * CELL, lo[1] + j * CELL, lo[2] + k * CELL, i);
  const ids = new Int32Array(v.length).fill(-1);
  const pos: number[] = [], idx: number[] = [];
  const step = [1, nx, nx * ny];
  for (let k = 0; k < nz - 1; k++) for (let j = 0; j < ny - 1; j++) for (let c = 0; c < nx - 1; c++) {
    const o = c + j * nx + k * nx * ny;
    let m = 0, px = 0, py = 0, pz = 0, hits = 0;
    for (let q = 0; q < 8; q++) if (v[o + (q & 1) + (q >> 1 & 1) * nx + (q >> 2) * nx * ny] < 0) m |= 1 << q;
    if (m === 0 || m === 255) continue;
    for (let q = 0; q < 8; q++) for (let a = 0; a < 3; a++) {
      const w = q | (1 << a);
      if (w === q || (m >> q & 1) === (m >> w & 1)) continue;
      const va = v[o + (q & 1) + (q >> 1 & 1) * nx + (q >> 2) * nx * ny], vb = v[o + (w & 1) + (w >> 1 & 1) * nx + (w >> 2) * nx * ny];
      const t = va / (va - vb);
      px += (q & 1) + (a === 0 ? t : 0); py += (q >> 1 & 1) + (a === 1 ? t : 0); pz += (q >> 2) + (a === 2 ? t : 0); hits++;
    }
    ids[o] = pos.length / 3;
    pos.push((lo[0] + (c + px / hits) * CELL - 36.3) / 20, -(lo[2] + (k + pz / hits) * CELL) / 20, (36 - lo[1] - (j + py / hits) * CELL) / 20);
  }
  for (let k = 1; k < nz - 1; k++) for (let j = 1; j < ny - 1; j++) for (let c = 1; c < nx - 1; c++) {
    const o = c + j * nx + k * nx * ny;
    for (let a = 0; a < 3; a++) {
      const s = v[o] < 0;
      if (s === v[o + step[a]] < 0) continue;
      const b = step[(a + 1) % 3], d = step[(a + 2) % 3];
      const q = [ids[o], ids[o - b], ids[o - b - d], ids[o - d]];
      idx.push(...(s ? q : q.reverse()));
    }
  }
  let vol = 0;
  const at = (i: number) => [pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]];
  for (let i = 0; i < idx.length; i += 4) for (const [p, q, r] of [[0, 1, 2], [0, 2, 3]]) {
    const A = at(idx[i + p]), B = at(idx[i + q]), C = at(idx[i + r]);
    vol += A[0] * (B[1] * C[2] - B[2] * C[1]) + A[1] * (B[2] * C[0] - B[0] * C[2]) + A[2] * (B[0] * C[1] - B[1] * C[0]);
  }
  if (vol < 0) for (let i = 0; i < idx.length; i += 4) [idx[i + 1], idx[i + 3]] = [idx[i + 3], idx[i + 1]];
  writeFileSync(`${out}/${name}.pos`, new Float32Array(pos));
  writeFileSync(`${out}/${name}.idx`, new Int32Array(idx));
  console.log(name, pos.length / 3, idx.length / 4);
}

mesh("frame", frame);
mesh("tooth", tooth);
mesh("boneBlood", boneBlood);
