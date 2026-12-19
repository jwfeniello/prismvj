// Applies a project document computed in C++ to the caller's live project
// without replacing its objects: anything with an id (layers, decks, groups,
// clips, effects, masks, media) keeps its identity wherever it moved, so
// code holding references (transports, editors, tests) sees the edit as the
// in-place change the JavaScript functions make.
const plain = value => value !== null && typeof value === 'object' && !Array.isArray(value);

function collect(value, pool, seen = new Set()) {
  if (!value || typeof value !== 'object' || seen.has(value)) return;
  seen.add(value);
  if (plain(value) && typeof value.id === 'string' && !pool.has(value.id)) pool.set(value.id, value);
  for (const item of Array.isArray(value) ? value : Object.values(value)) collect(item, pool, seen);
}

function adopt(existing, value, pool) {
  if (Array.isArray(value)) {
    const list = Array.isArray(existing) ? existing : [];
    const items = value.map((item, index) => adopt(list[index], item, pool));
    list.length = 0;
    list.push(...items);
    return list;
  }
  if (plain(value)) {
    // The object already in this place keeps it when its id matches (ids need not be
    // unique everywhere: effect ids can repeat across owners); a moved object is
    // found by id; anything else is new.
    const samePlace = plain(existing) && (typeof value.id !== 'string' ? typeof existing.id !== 'string' : existing.id === value.id);
    const target = samePlace ? existing : typeof value.id === 'string' && pool.has(value.id) ? pool.get(value.id) : {};
    assign(target, value, pool);
    return target;
  }
  return value;
}

function assign(target, source, pool) {
  for (const key of Object.keys(target)) if (!Object.prototype.hasOwnProperty.call(source, key)) delete target[key];
  for (const [key, value] of Object.entries(source)) {
    if (key === 'clips' && plain(value)) {
      // Layer clip maps stay prototype-free objects.
      const map = plain(target.clips) ? target.clips : Object.create(null);
      for (const deck of Object.keys(map)) if (!Object.prototype.hasOwnProperty.call(value, deck)) delete map[deck];
      for (const [deck, row] of Object.entries(value)) map[deck] = adopt(map[deck], row, pool);
      target.clips = map;
    } else target[key] = adopt(target[key], value, pool);
  }
}

// Returns the id -> object pool of the project before the change, so results
// (a removed layer, a moved clip) can be handed back as the caller's objects.
export function mergeProject(project, next) {
  const pool = new Map();
  collect(project, pool);
  assign(project, next, pool);
  return pool;
}

export function lookup(project, pool, id) {
  if (typeof id !== 'string') return id ?? null;
  const fresh = new Map();
  collect(project, fresh);
  return fresh.get(id) || pool.get(id) || null;
}
