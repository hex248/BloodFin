// lights and renders the meshes from shapes.ts. run by ./build through baku.
import bpy from 'bpy';
const D = bpy.data, C = bpy.context;
await ba.session.reset({ width: params.size, height: params.size });
const sc = C.scene;
sc.render.engine = 'CYCLES';
sc.cycles.device = 'GPU';
sc.cycles.samples = params.samples;
sc.cycles.use_denoising = true;
sc.cycles.max_bounces = 16;
sc.cycles.transmission_bounces = 12;
sc.render.film_transparent = true;
sc.view_settings.exposure = 0.55;
sc.view_settings.view_transform = 'AgX';
sc.view_settings.look = 'AgX - Medium High Contrast';

const world = D.worlds.new('W');
sc.world = world;
world.use_nodes = true;
const bg = world.node_tree.nodes.get('Background');
bg.inputs.get('Color').default_value = [0.5, 0.6, 0.9, 1];
bg.inputs.get('Strength').default_value = 0.18;

function material(name, props, build) {
  const m = D.materials.new(name);
  m.use_nodes = true;
  const b = m.node_tree.nodes.get('Principled BSDF');
  for (const [k, v] of Object.entries(props)) b.inputs.get(k).default_value = v;
  if (build) build(m.node_tree, b);
  return m;
}
const blood = material('Blood', {
  'Base Color': [0.15, 0.0008, 0.0028, 1], 'Roughness': 0.09, 'Specular IOR Level': 0.6,
  'Coat Weight': 1, 'Coat Roughness': 0.03, 'Subsurface Weight': 0.25, 'Subsurface Scale': 0.12, 'Subsurface Radius': [1, 0.06, 0.04],
});
const skeleton = material('Skeleton', { 'Roughness': 0.42, 'Subsurface Weight': 0.15, 'Subsurface Scale': 0.1, 'Coat Weight': 0.15, 'Coat Roughness': 0.3 }, (nt, b) => {
  const noise = nt.nodes.new('ShaderNodeTexNoise');
  const geo = nt.nodes.new('ShaderNodeNewGeometry');
  nt.links.new(geo.outputs.get('Position'), noise.inputs.get('Vector'));
  noise.inputs.get('Scale').default_value = 2.2;
  noise.inputs.get('Detail').default_value = 6;
  const ramp = nt.nodes.new('ShaderNodeValToRGB');
  ramp.color_ramp.elements[0].position = 0.3;
  ramp.color_ramp.elements[1].position = 0.65;
  ramp.color_ramp.elements[0].color = [0.5, 0.36, 0.2, 1];
  ramp.color_ramp.elements[1].color = [0.8, 0.7, 0.53, 1];
  nt.links.new(noise.outputs[0], ramp.inputs[0]);
  // creases collect dirt
  const ao = nt.nodes.new('ShaderNodeAmbientOcclusion');
  ao.inputs.get('Distance').default_value = 0.35;
  const mix = nt.nodes.new('ShaderNodeMix');
  mix.data_type = 'RGBA';
  mix.inputs.get('A').default_value = [0.13, 0.05, 0.025, 1];
  nt.links.new(ao.outputs.get('AO'), mix.inputs.get('Factor'));
  nt.links.new(ramp.outputs.get('Color'), mix.inputs.get('B'));
  nt.links.new(mix.outputs.get('Result'), b.inputs.get('Base Color'));
});
function load(name, mat) {
  const f = (ext) => { const b = fs.read_bytes(`${params.meshes}/${name}.${ext}`); return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength); };
  const ob = D.objects.new(name, D.meshes.new(name));
  sc.collection.objects.link(ob);
  const face_vertices = new Int32Array(f('idx'));
  bulk.mesh_upload({ object: name, positions: new Float32Array(f('pos')), face_vertices, face_sizes: new Int32Array(face_vertices.length / 4).fill(4), smooth: true });
  ob.data.materials.append(mat);
}
load('frame', skeleton);
load('tooth', skeleton);
load('boneBlood', blood);

function area(name, location, target, size, power, color) {
  const l = D.lights.new(name, 'AREA');
  l.shape = 'RECTANGLE';
  l.size = size[0]; l.size_y = size[1]; l.energy = power; l.color = color;
  const o = D.objects.new(name, l);
  sc.collection.objects.link(o);
  o.location = location;
  if (name === 'front') { o.visible_glossy = false; o.visible_transmission = false; }
  const v = [0, 1, 2].map((i) => target[i] - location[i]);
  o.rotation_euler = Vector(v).to_track_quat('-Z', 'Y').to_euler();
}
area('key', [-5, -7, 6], [0, 0, 0], [3, 3], 620, [1, 0.95, 0.9]);
area('strip', [6, -4, 1], [0, 0, -0.4], [0.8, 6], 260, [0.75, 0.85, 1]);
area('top', [0, 2.5, 7], [0, 0, 0], [6, 2], 420, [1, 0.96, 0.95]);
area('front', [1, -11, -1], [0, 0, 0], [7, 7], 170, [1, 0.97, 0.95]);

const cd = D.cameras.new('Cam');
cd.lens = 110;
const cam = D.objects.new('Cam', cd);
sc.collection.objects.link(cam);
sc.camera = cam;
const [x, z, cz, span] = [0.55, 0.5, -0.72, 6.05];
const dist = span / (36 / 110);
cam.location = [x * dist * 0.18, -dist, cz + z * dist * 0.18];
cam.rotation_euler = Vector([0, 0, cz]).sub(cam.location).to_track_quat('-Z', 'Y').to_euler();
C.view_layer.update();
await ba.render.frame({ path: params.out, attach: 'none', file_format: 'PNG' });
