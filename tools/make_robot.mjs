// Makes assets/models/robot.glb, a small character with several animations: node tools/make_robot.mjs assets/models/robot.glb
// Faces +Z as glTF asks for, stands on y = 0, about 1.8 m tall.
import fs from 'node:fs';

// ---- Bones: name, parent, position relative to the parent ----
const bones = [['Hips', -1, [0, .95, 0]], ['Spine', 0, [0, .15, 0]], ['Chest', 1, [0, .22, 0]], ['Head', 2, [0, .28, 0]]];
for (const [side, x] of [['L', 1], ['R', -1]]) {
  const b = bones.length;
  bones.push([`UpperArm${side}`, 2, [.27 * x, .14, 0]], [`LowerArm${side}`, b, [0, -.27, 0]], [`Hand${side}`, b + 1, [0, -.25, 0]]);
  bones.push([`UpperLeg${side}`, 0, [.12 * x, -.04, 0]], [`LowerLeg${side}`, b + 3, [0, -.41, 0]], [`Foot${side}`, b + 4, [0, -.42, 0]]);
}
const index = n => bones.findIndex(b => b[0] === n);
const world = bones.map(() => [0, 0, 0]);
bones.forEach(([, p, at], i) => { world[i] = at.map((v, k) => v + (p < 0 ? 0 : world[p][k])); });

// ---- Mesh: rounded shapes around the bones, bending smoothly at elbows and knees ----
const parts = [{ name: 'Body', color: [.16, .42, .78, 1], metal: .1, rough: .45 }, { name: 'Joints', color: [.12, .13, .16, 1], metal: .7, rough: .35 }, { name: 'Eyes', color: [1, .85, .4, 1], glow: [1, .7, .2] }]
  .map(m => ({ ...m, pos: [], nor: [], joints: [], weights: [], morph: [], idx: [] }));
const smooth = t => { t = Math.min(Math.max(t, 0), 1); return t * t * (3 - 2 * t); };
// Rings along y from `top` to `bottom`; radius(t) gives [x, z] radii; bend(y) gives [[bone, weight], ...].
function tube(part, [cx, , cz], top, bottom, radius, bend, rings = 14, sides = 16) {
  const p = parts[part], base = p.pos.length;
  for (let r = 0; r <= rings; r++) for (let s = 0; s <= sides; s++) {
    const t = r / rings, a = s / sides * 2 * Math.PI, y = top + (bottom - top) * t, [rx, rz] = radius(t), d = 1e-3;
    const [ax] = radius(Math.max(t - d, 0)), [bx] = radius(Math.min(t + d, 1)), slope = (bx - ax) / ((Math.min(t + d, 1) - Math.max(t - d, 0)) * (bottom - top));
    let n = [Math.cos(a) * rz, -slope * rx * (rz / rx || 1), Math.sin(a) * rx];
    if (rx < 1e-6) n = [0, t < .5 ? 1 : -1, 0];
    const l = Math.hypot(...n) || 1;
    p.pos.push([cx + Math.cos(a) * rx, y, cz + Math.sin(a) * rz]); p.nor.push(n.map(v => v / l)); p.morph.push([0, 0, 0]);
    const w = bend(y); p.joints.push([0, 1, 2, 3].map(k => w[k]?.[0] ?? 0)); p.weights.push([0, 1, 2, 3].map(k => w[k]?.[1] ?? 0));
  }
  for (let r = 0; r < rings; r++) for (let s = 0; s < sides; s++) { const i = base + r * (sides + 1) + s, j = i + sides + 1; p.idx.push(i, i + 1, j, i + 1, j + 1, j); }
  return [base, p.pos.length];
}
const capsule = (r, k = .16) => t => { const e = Math.min(t, 1 - t) / k, f = e < 1 ? Math.sqrt(1 - (1 - e) ** 2) : 1; const v = typeof r === 'function' ? r(t) : [r, r]; return v.map(x => x * f); };
const ball = (part, c, r, bone, squash = [1, 1, 1]) => tube(part, c, c[1] + r * squash[1], c[1] - r * squash[1], t => { const v = Math.sqrt(Math.max(0, 1 - (2 * t - 1) ** 2)) * r; return [v * squash[0], v * squash[2]]; }, () => [[index(bone), 1]], 10, 14);
const between = (upper, lower, y, soft = .07) => v => { const w = smooth((y + soft - v) / (2 * soft)); return [[index(upper), 1 - w], [index(lower), w]]; };

tube(0, [0, 0, 0], 1.53, .86, capsule(t => [.2 - .05 * Math.sin(t * Math.PI), .13]), y => { const a = smooth((1.4 - y) / .25), b = smooth((1.16 - y) / .16); return [[2, 1 - a], [1, a * (1 - b)], [0, a * b]]; }, 18, 22);
tube(1, [0, 0, 0], 1.62, 1.48, () => [.06, .06], () => [[index('Head'), 1]], 2);
const [h0, h1] = ball(0, [0, 1.74, 0], .16, 'Head', [1, .9, 1]);
for (let i = h0; i < h1; i++) parts[0].morph[i] = parts[0].pos[i].map((v, k) => (v - [0, 1.6, 0][k]) * .6);
for (const x of [-1, 1]) { const [a, b] = ball(2, [.06 * x, 1.75, .14], .03, 'Head'); for (let i = a; i < b; i++) parts[2].morph[i] = parts[2].pos[i].map((v, k) => (v - [0, 1.6, 0][k]) * .6); }
for (const [side, x] of [['L', 1], ['R', -1]]) {
  const arm = world[index('UpperArm' + side)], elbow = world[index('LowerArm' + side)], hand = world[index('Hand' + side)];
  tube(0, arm, arm[1] + .06, hand[1], capsule(.055), between('UpperArm' + side, 'LowerArm' + side, elbow[1]), 18);
  ball(1, arm, .075, 'UpperArm' + side); ball(1, [hand[0], hand[1] - .04, hand[2]], .062, 'Hand' + side, [.8, 1.2, 1]);
  const leg = world[index('UpperLeg' + side)], knee = world[index('LowerLeg' + side)], foot = world[index('Foot' + side)];
  tube(0, leg, leg[1] + .05, foot[1], capsule(t => [.085 - .03 * t, .09 - .03 * t], .12), between('UpperLeg' + side, 'LowerLeg' + side, knee[1], .09), 20);
  ball(1, [foot[0], .055, foot[2] + .05], .075, 'Foot' + side, [.85, .73, 1.75]);
}

// ---- Animations: for each a function of the time from 0 to 1 that gives rotations (degrees around x, y, z) ----
const sin = t => Math.sin(t * 2 * Math.PI), cos = t => Math.cos(t * 2 * Math.PI), up = v => Math.max(v, 0);
const step = (t, a) => { // legs and arms of walking and running; negative angles are forwards
  const r = {};
  for (const [side, s] of [['L', sin(t)], ['R', -sin(t)]]) {
    const c = side === 'L' ? cos(t) : -cos(t);
    r['UpperLeg' + side] = [-a.leg * s - a.lift * up(c), 0, 0]; r['LowerLeg' + side] = [a.bent + a.knee * up(c), 0, 0]; r['Foot' + side] = [a.leg * .35 * s - a.bent * .6, 0, 0];
    r['UpperArm' + side] = [a.arm * s, 0, side === 'L' ? 6 : -6]; r['LowerArm' + side] = [-a.elbow - a.arm * .3 * up(-s), 0, 0];
  }
  return { ...r, Hips: [a.lean, a.turn * sin(t), 0], Chest: [0, -a.turn * 1.8 * sin(t), 0], Head: [-a.lean * .8, a.turn * .8 * sin(t), 0], y: a.bob * cos(2 * t) - a.low };
};
const clips = {
  Idle: [2.4, t => ({ Spine: [1.5 * sin(t), 0, 0], Chest: [1.5 * sin(t), 0, 0], Head: [-2 * sin(t), 5 * sin(t), 0], UpperArmL: [2 * sin(t), 0, 7], UpperArmR: [2 * sin(t), 0, -7], LowerArmL: [-12, 0, 0], LowerArmR: [-12, 0, 0], y: .004 * sin(t) })],
  Walk: [1, t => step(t, { leg: 27, lift: 6, knee: 42, bent: 6, arm: 24, elbow: 16, lean: 3, turn: 5, bob: .012, low: .012 })],
  Run: [.62, t => step(t, { leg: 46, lift: 22, knee: 78, bent: 16, arm: 48, elbow: 80, lean: 13, turn: 8, bob: .035, low: .05 })],
  Wave: [1.2, t => ({ UpperArmR: [0, 0, -140], LowerArmR: [0, 0, -18 + 28 * sin(t)], HandR: [0, 0, 14 * sin(t + .1)] })],
  Jump: [.9, t => { const c = t < .22 ? smooth(t / .22) : t < .36 ? 1 - smooth((t - .22) / .14) : t > .8 ? smooth((t - .8) / .08) * (1 - smooth((t - .88) / .12)) : 0, a = t > .22 && t < .85 ? Math.sin((t - .22) / .63 * Math.PI) : 0;
    const r = { Hips: [18 * c, 0, 0], y: -.2 * c }; for (const s of ['L', 'R']) { r['UpperLeg' + s] = [-62 * c - 25 * a, 0, 0]; r['LowerLeg' + s] = [95 * c + 45 * a, 0, 0]; r['Foot' + s] = [-38 * c + 25 * a, 0, 0]; r['UpperArm' + s] = [45 * c - 120 * a, 0, s === 'L' ? 10 : -10]; r['LowerArm' + s] = [-20, 0, 0]; } return r; }],
};
const quat = ([x, y, z]) => { const [a, b, c] = [x, y, z].map(v => v * Math.PI / 360), q = (p, r) => [p[3] * r[0] + p[0] * r[3] + p[1] * r[2] - p[2] * r[1], p[3] * r[1] - p[0] * r[2] + p[1] * r[3] + p[2] * r[0], p[3] * r[2] + p[0] * r[1] - p[1] * r[0] + p[2] * r[3], p[3] * r[3] - p[0] * r[0] - p[1] * r[1] - p[2] * r[2]];
  return q(q([0, 0, Math.sin(c), Math.cos(c)], [0, Math.sin(b), 0, Math.cos(b)]), [Math.sin(a), 0, 0, Math.cos(a)]); };

// ---- glTF ----
const doc = { asset: { version: '2.0', generator: 'tools/make_robot.mjs' }, scene: 0, scenes: [{ nodes: [0, bones.length] }], nodes: [], meshes: [], skins: [], materials: [], accessors: [], bufferViews: [], buffers: [], animations: [] };
const chunks = []; let size = 0;
const accessor = (array, type, componentType, extra = {}) => { const b = Buffer.from(array.buffer), n = { SCALAR: 1, VEC3: 3, VEC4: 4, MAT4: 16 }[type]; doc.bufferViews.push({ buffer: 0, byteOffset: size, byteLength: b.length }); chunks.push(b); size += b.length; while (size % 4) { chunks.push(Buffer.alloc(1)); size++; } doc.accessors.push({ bufferView: doc.bufferViews.length - 1, componentType, count: array.length / n, type, ...extra }); return doc.accessors.length - 1; };
const f32 = (rows, type, extra) => accessor(new Float32Array(rows.flat()), type, 5126, extra);
const box = rows => ({ min: [0, 1, 2].map(k => Math.fround(Math.min(...rows.map(r => r[k])))), max: [0, 1, 2].map(k => Math.fround(Math.max(...rows.map(r => r[k])))) });
bones.forEach(([name, , at], i) => { const children = bones.flatMap((b, k) => b[1] === i ? [k] : []); doc.nodes.push({ name, translation: at, ...(children.length ? { children } : {}) }); });
doc.nodes.push({ name: 'Robot', mesh: 0, skin: 0 });
doc.skins.push({ joints: bones.map((_, i) => i), skeleton: 0, inverseBindMatrices: accessor(new Float32Array(world.flatMap(w => [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -w[0], -w[1], -w[2], 1])), 'MAT4', 5126) });
doc.meshes.push({ name: 'Robot', extras: { targetNames: ['BigHead'] }, weights: [0], primitives: parts.map((p, i) => {
  doc.materials.push({ name: p.name, pbrMetallicRoughness: { baseColorFactor: p.color, metallicFactor: p.metal ?? 0, roughnessFactor: p.rough ?? .5 }, ...(p.glow ? { emissiveFactor: p.glow } : {}) });
  return { attributes: { POSITION: f32(p.pos, 'VEC3', box(p.pos)), NORMAL: f32(p.nor, 'VEC3'), JOINTS_0: accessor(new Uint8Array(p.joints.flat()), 'VEC4', 5121), WEIGHTS_0: f32(p.weights, 'VEC4') },
    indices: accessor(new Uint16Array(p.idx), 'SCALAR', 5123), material: i, targets: [{ POSITION: f32(p.morph, 'VEC3', box(p.morph)) }] };
}) });
for (const [name, [seconds, pose]] of Object.entries(clips)) {
  const keys = Math.round(seconds * 30), times = Array.from({ length: keys + 1 }, (_, i) => i / keys * seconds), poses = times.map(t => pose(t / seconds));
  const input = f32(times.map(t => [t]), 'SCALAR', { min: [0], max: [Math.fround(seconds)] }), anim = { name, samplers: [], channels: [] };
  const add = (node, path, output) => { anim.channels.push({ sampler: anim.samplers.length, target: { node, path } }); anim.samplers.push({ input, output, interpolation: 'LINEAR' }); };
  for (const bone of Object.keys(poses[0])) {
    if (bone === 'y') add(0, 'translation', f32(poses.map(p => [0, .95 + p.y, 0]), 'VEC3'));
    else add(index(bone), 'rotation', f32(poses.map(p => quat(p[bone])), 'VEC4'));
  }
  doc.animations.push(anim);
}
doc.buffers.push({ byteLength: size });
const pad = (b, c) => Buffer.concat([b, Buffer.alloc((4 - b.length % 4) % 4, c)]), json = pad(Buffer.from(JSON.stringify(doc)), 0x20), bin = pad(Buffer.concat(chunks), 0);
const head = (...v) => { const b = Buffer.alloc(v.length * 4); v.forEach((x, i) => b.writeUInt32LE(x, i * 4)); return b; };
fs.writeFileSync(process.argv[2], Buffer.concat([head(0x46546C67, 2, 28 + json.length + bin.length, json.length, 0x4E4F534A), json, head(bin.length, 0x004E4942), bin]));
console.log(`${parts.reduce((n, p) => n + p.idx.length / 3, 0)} triangles, ${28 + json.length + bin.length} bytes`);
