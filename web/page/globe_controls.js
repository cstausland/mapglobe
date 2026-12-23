// The small panel on the globe: nearer, farther, north up, the whole screen, and what is
// shown. A switch does not change this page's globe: it asks the Python program, which
// then steers every page, so that all of them, and the program, agree.

const ICONS = {
  nearer: '<path d="M10 4v12M4 10h12"/>',
  farther: '<path d="M4 10h12"/>',
  north: '<g class="needle"><path class="north" d="M10 2 13 10H7Z"/><path class="south" d="M10 18 7 10h6Z"/></g>',
  whole: '<path d="M3 7V3h4M13 3h4v4M17 13v4h-4M7 17H3v-4"/>',
  shown: '<path d="M10 3 18 7.5 10 12 2 7.5ZM3 11.5 10 15.5 17 11.5"/>',
};
const SWITCHES = {lighting: "Lighting", terrain: "Terrain", stars: "Stars", coastlines: "Coastlines"};

/// Put the panel in this element. key(name): press a key of the globe. ask(name, on): ask
/// the program for a switch; ask("map", name) for a map and ask("polar", name, on) for
/// a polar one, which lies over it. Returns {view, maps}, functions that show the globe's view and
/// its maps (page_view and page_maps in main.cpp) in the panel.
export function add_controls(place, {key, ask}) {
  const panel = document.createElement("div");
  panel.className = "controls";
  panel.setAttribute("role", "toolbar");
  panel.setAttribute("aria-label", "The globe");
  const button = (name, label, clicked) => {
    const b = document.createElement("button");
    b.type = "button";
    b.title = label;
    b.setAttribute("aria-label", label);
    b.innerHTML = `<svg viewBox="0 0 20 20" aria-hidden="true">${ICONS[name]}</svg>`;
    b.addEventListener("click", clicked);
    panel.append(b);
    return b;
  };
  button("nearer", "Zoom in", () => key("Plus"));
  button("farther", "Zoom out", () => key("Minus"));
  const north = button("north", "North up", () => key("N"));
  if (document.fullscreenEnabled) {
    const whole = button("whole", "Full screen", () => (document.fullscreenElement
      ? document.exitFullscreen() : document.documentElement.requestFullscreen()).catch(() => {}));
    document.addEventListener("fullscreenchange", () => {
      whole.title = document.fullscreenElement ? "Leave full screen" : "Full screen";
      whole.setAttribute("aria-label", whole.title);
    });
  }
  const list = document.createElement("div");
  list.className = "switches";
  list.id = "globe-switches";
  list.hidden = true;
  const open = (on) => {
    list.hidden = !on;
    shown.setAttribute("aria-expanded", String(on));
  };
  const shown = button("shown", "What is shown", () => open(list.hidden));
  shown.setAttribute("aria-controls", list.id);
  open(false);
  const choice = (group, type, text, changed) => {
    const label = document.createElement("label");
    const box = document.createElement("input");
    const said = document.createElement("span");
    box.type = type;
    box.addEventListener("change", () => changed(box.checked));
    said.textContent = text;
    label.title = text;
    label.append(box, said);
    group.append(label);
    return box;
  };
  const group = (label, role) => {
    const part = document.createElement("div");
    part.setAttribute("role", role);
    part.setAttribute("aria-label", label);
    list.append(part);
    return part;
  };
  const maps = group("Maps", "radiogroup");
  const caps = group("At the poles", "group");
  const switches = group("The globe", "group");
  const boxes = {};
  for (const [name, text] of Object.entries(SWITCHES)) {
    boxes[name] = choice(switches, "checkbox", text, (on) => ask(name, on));
  }
  panel.append(list);
  // The mouse leaves the keys with the globe
  panel.addEventListener("mousedown", (e) => e.preventDefault());
  panel.addEventListener("keydown", (e) => {
    if (e.key === "Escape" && !list.hidden) {
      open(false);
      shown.focus();
    }
  });
  document.addEventListener("pointerdown", (e) => {
    if (!panel.contains(e.target)) {
      open(false);
    }
  });
  place.append(panel);

  const needle = north.querySelector(".needle");
  let turned = 0;
  let last = "";
  const show_view = (view) => {
    // The short way round from where the needle is
    turned += ((-view.camera.heading - turned) % 360 + 540) % 360 - 180;
    needle.style.transform = `rotate(${turned}deg)`;
    const now = JSON.stringify(view.shown);
    if (now !== last) { // a switch just used waits for the program's answer
      last = now;
      for (const [name, box] of Object.entries(boxes)) {
        box.checked = view.shown[name];
      }
    }
  };

  let names = "";
  let of_maps = [];
  const show_maps = (all) => {
    const now = JSON.stringify(all.map(({name, title, polar}) => [name, title, polar]));
    if (now !== names) {
      names = now;
      maps.replaceChildren();
      caps.replaceChildren();
      of_maps = all.map(({name, title, polar}) => {
        const box = polar
          ? choice(caps, "checkbox", title, (on) => ask("polar", name, on))
          : choice(maps, "radio", title, () => ask("map", name));
        box.name = polar ? "" : "globe-map";
        return box;
      });
      maps.hidden = maps.children.length < 2; // nothing to choose
      caps.hidden = caps.children.length === 0;
    }
    all.forEach(({shown}, k) => { of_maps[k].checked = shown; });
  };
  return {view: show_view, maps: show_maps};
}
