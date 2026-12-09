function make_persist_handler(seed, mult) {
  let acc = seed;
  return function(x) {
    acc = (acc * mult + x + 17) & 0x3fffffff;
    return acc;
  };
}

class PersistEventBus {
  constructor() {
    this.handlers = [
      make_persist_handler(3, 5),
      make_persist_handler(7, 3),
      make_persist_handler(11, 7),
      make_persist_handler(13, 9)
    ];
  }
  emit(ch, payload) {
    const fn = this.handlers[ch];
    return fn(payload);
  }
}

function persist_event_bus_setup() { return new PersistEventBus(); }
function persist_event_bus_step(bus, i) {
  return bus.emit(i & 3, (i * 7 + 3) & 255);
}
globalThis.persist_event_bus_setup = persist_event_bus_setup;
globalThis.persist_event_bus_step = persist_event_bus_step;
