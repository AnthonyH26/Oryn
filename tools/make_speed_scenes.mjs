// Makes the scenes in tests/speed, which show whether a change has made the engine slower:
//     node tools/make_speed_scenes.mjs
//     VulkanEngine.exe --measure tests/speed/Speed.oryn --compare before.json
// They never change by chance. When they are changed on purpose, earlier results no longer count.
// The ground of Landscape.scene is in Landscape.terrain. It was made with the agent tool `terrain`:
// landscape (height 40, hills 120, seed 7), then cover Rock on slopes from 28 to 90 degrees.
import fs from 'fs'
import path from 'path'
import { fileURLToPath } from 'url'

const folder = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', 'tests', 'speed')
const assets = '../../../assets/'

// Always the same numbers from 0 to 1.
let state = 1
const random = () => { state = (state * 48271) % 2147483647; return state / 2147483647 }
const between = (a, b) => +(a + (b - a) * random()).toFixed(3)
const color = () => [between(0.2, 0.9), between(0.2, 0.9), between(0.2, 0.9)]

function scene(name, environment, entities) {
    entities.forEach((e, i) => { e.id ??= i + 1000 })
    const lines = entities.map(e => '    ' + JSON.stringify(e)).join(',\n')
    fs.writeFileSync(path.join(folder, 'scenes', name + '.scene'), `{\n  "version": 6,\n  "environment": ${JSON.stringify(environment)},\n  "entities": [\n${lines}\n  ]\n}\n`)
}
const sun = (elevation = 45) => ({ name: 'Sun', position: [0, 10, 0], rotation: [-elevation, 40, 0], light: { type: 'directional', intensity: 1, shadows: true } })
const floor = size => ({ name: 'Floor', position: [0, 0, 0], scale: [size, 1, size], mesh: { shape: 'Plane' }, material: { color: [0.45, 0.45, 0.45], roughness: 0.7 }, rigidBody: { type: 'static' } })
// The view goes around the middle, so that everything is seen once.
const view = (height, distance, down, speed = 24) => [
    { id: 1, name: 'Middle', position: [0, height, 0], scripts: { files: [{ file: '../assets/turn.py', values: { speed } }] } },
    { id: 2, parent: 1, name: 'View', position: [0, 0, distance], rotation: [-down, 0, 0], camera: { mode: 'fixed', fov: 60, near: 0.1, far: 1000 } },
]

fs.mkdirSync(path.join(folder, 'scenes'), { recursive: true })
fs.mkdirSync(path.join(folder, 'assets'), { recursive: true })
fs.writeFileSync(path.join(folder, 'Speed.oryn'), JSON.stringify({ version: 1, name: 'Speed', startScene: 'scenes/Objects.scene', assets: 'assets' }, null, 2) + '\n')
fs.writeFileSync(path.join(folder, 'assets', 'turn.py'), 'from oryn import Script\n\n\nclass Turn(Script):\n    """Turns around itself."""\n    speed = 24.0  # degrees per second\n\n    def update(self, dt):\n        self.entity.rotate((0, 1, 0), self.speed * dt)\n')

// Many objects: finding out what is visible, and drawing it.
{
    const shapes = ['Cube', 'Sphere', 'Cylinder', 'Cone', 'Torus'], all = [...view(8, 60, 8), sun(), floor(400)]
    for (let i = 0; i < 4000; ++i) all.push({ name: 'Thing', position: [between(-150, 150), 0.6, between(-150, 150)], rotation: [0, between(0, 360), 0], mesh: { shape: shapes[i % 5] }, material: { color: color(), roughness: between(0.2, 0.9), metallic: i % 7 ? 0 : 1 } })
    scene('Objects', { shadowDistance: 120 }, all)
}
// Physics: boxes and balls that fall onto each other.
{
    const all = [...view(6, 34, 10), sun(), floor(200)]
    for (let i = 0; i < 1500; ++i) all.push({ name: 'Body', position: [(i % 10) * 1.25 - 6 + between(-0.1, 0.1), 1 + Math.floor(i / 100) * 1.3, (Math.floor(i / 10) % 10) * 1.25 - 6 + between(-0.1, 0.1)], mesh: { shape: i % 3 ? 'Cube' : 'Sphere' }, material: { color: color() }, rigidBody: { type: 'dynamic', mass: 1 } })
    scene('Bodies', {}, all)
}
// Light: many lamps, some with shadows, a mirror, glass, fog with beams.
{
    const all = [...view(3, 13, 6), floor(40)]
    for (let i = 0; i < 80; ++i) all.push({ name: 'Lamp', position: [between(-16, 16), between(0.6, 4), between(-16, 16)], light: { type: i % 3 ? 'point' : 'spot', color: color(), intensity: 6, range: 9, shadows: i < 6 } })
    for (let i = 0; i < 60; ++i) all.push({ name: 'Pillar', position: [between(-15, 15), 1.5, between(-15, 15)], scale: [0.6, 3, 0.6], mesh: { shape: i % 2 ? 'Cylinder' : 'Cube' }, material: { color: color(), roughness: 0.3, colorMap: assets + 'textures/bricks_color.png', normalMap: assets + 'textures/bricks_normal.png' } })
    for (let i = 0; i < 8; ++i) all.push({ name: 'Glass', position: [between(-8, 8), 1, between(-8, 8)], mesh: { shape: 'Sphere' }, scale: [2, 2, 2], material: { color: [0.9, 0.95, 1], opacity: 0.2, roughness: 0.05, refraction: 1.5 } })
    all.push({ name: 'Mirror', position: [0, 2.5, -17], rotation: [90, 0, 0], scale: [14, 1, 5], mesh: { shape: 'Plane' }, material: { color: [0.9, 0.9, 0.9], metallic: 1, roughness: 0, mirror: true } })
    scene('Lights', { fog: 0.03, fogColor: [0.05, 0.05, 0.07], fogLight: 1, groundCollision: false }, all)
}
// Characters that are animated and find their way, scripts, fires and smoke.
{
    // Walks and runs like the character of the sample scene.
    const sample = JSON.parse(fs.readFileSync(path.join(folder, '..', '..', 'scenes', 'character.scene'), 'utf8'))
    const walking = sample.entities.find(e => e.player && e.animation).animation
    const all = [...view(5, 24, 12), sun(30), floor(120)]
    for (let i = 0; i < 12; ++i) all.push({ id: 100 + i, name: 'Goal', position: [between(-25, 25), 0.5, between(-25, 25)], scripts: { files: [{ file: '../assets/turn.py', values: { speed: 90 } }] }, mesh: { shape: 'Cone' }, material: { color: color() } })
    for (let i = 0; i < 80; ++i) all.push({ name: 'Somebody', position: [between(-28, 28), 0.95, between(-28, 28)], mesh: { model: assets + 'characters/mannequin.glb' }, navigator: { target: 100 + i % 12 }, animation: walking })
    for (let i = 0; i < 40; ++i) all.push({ name: 'Wall', position: [between(-28, 28), 1, between(-28, 28)], rotation: [0, 90 * (i % 2), 0], scale: [4, 2, 0.4], mesh: { shape: 'Cube' }, material: { color: color() }, rigidBody: { type: 'static' } })
    for (let i = 0; i < 24; ++i) all.push({ name: 'Fire', position: [between(-25, 25), 0.1, between(-25, 25)], particles: { effect: i % 2 ? 'fire' : 'smoke', rate: 400, warm: true } })
    scene('Crowd', {}, all)
}
// Outside: ground, grass, trees, and the sky by the time of day.
{
    const file = path.join(folder, 'scenes', 'Landscape.scene')
    if (!fs.existsSync(file)) scene('Landscape', { dayNight: true, time: 9, clouds: 0.4, shadowDistance: 150, wind: 3 }, [...view(45, 70, 18), sun(),
        { id: 10, name: 'Ground', position: [0, 0, 0], rigidBody: { type: 'static' }, terrain: { tiles: 8,
            layers: [{ name: 'Grass', color: [0.33, 0.45, 0.19], size: 4, variation: 0.35 }, { name: 'Rock', color: [0.47, 0.45, 0.42], size: 4, variation: 0.6 }],
            plants: [{ name: 'Meadow', kind: 'grass', layer: 'Grass', amount: 1600, height: 0.35 }, { name: 'Firs', kind: 'conifer', layer: 'Grass', amount: 0.6, height: 12, patches: 0.6 }] } }])
}
