// Kliko, phone side: reads the bin schedule from Home Assistant through the
// Home Assistant Bridge plugin, sends it to the watch and manages the timeline pins.

var HA_PLUGIN = 'a74370b6-929c-4ec0-b7ee-2fc6fca8db57';
var SENSOR = 'sensor.bin_schedule';
var MAX_ITEMS = 24;  // same as in main.c
var PIN_HOUR = 18;   // local time, the evening before collection

// Waste types (bits, same values as in main.c)
var REST = 1, GFT = 2, PMD = 4, PAPER = 8;

var PINS_OFF = 0, PINS_OK = 1, PINS_NO_PERMISSION = 2, PINS_UNSUPPORTED = 3;

var CACHE_KEY = 'kliko_schedule';
var PINS_KEY = 'kliko_pins';

var pinsWanted = false;
var remindWanted = false;  // vibrate when the pin's time comes

// ---- Small helpers ---------------------------------------------------------
function load(key, fallback) {
  try {
    return JSON.parse(localStorage.getItem(key)) || fallback;
  } catch (e) {
    return fallback;
  }
}

function save(key, value) {
  localStorage.setItem(key, JSON.stringify(value));
}

// Sent one after the other: the watch can only take one message at a time.
var queue = [], sending = false;
function send(message) {
  queue.push({ message: message, tries: 0 });
  pump();
}
function pump() {
  if (sending || !queue.length) { return; }
  sending = true;
  var item = queue[0];
  Pebble.sendAppMessage(item.message, function() {
    queue.shift();
    sending = false;
    pump();
  }, function() {
    sending = false;
    if (++item.tries >= 3) {
      console.log('Message to watch failed: ' + JSON.stringify(item.message));
      queue.shift();
    }
    setTimeout(pump, 500);
  });
}

function two(n) {
  return (n < 10 ? '0' : '') + n;
}

function parts(date) {  // 20270102 -> year, month, day
  return { y: Math.floor(date / 10000), m: Math.floor(date / 100) % 100, d: date % 100 };
}

function today() {
  var now = new Date();
  return now.getFullYear() * 10000 + (now.getMonth() + 1) * 100 + now.getDate();
}

function typeNames(types) {
  var names = [];
  if (types & REST) { names.push('Rest'); }
  if (types & GFT) { names.push('GFT'); }
  if (types & PAPER) { names.push('Paper'); }
  if (types & PMD) { names.push('PMD'); }
  return names.join(' + ');
}

// ---- Schedule --------------------------------------------------------------
// Turns a calendar title such as "Tilburg: Rest" into waste types.
function typesFrom(title) {
  var name = title.split(':').pop().toLowerCase().trim();
  // Afvalwijzer only uses the bare name "rest" for the first half of a combined
  // "rest-gft" collection. Rest waste on its own is called "restafval".
  if (name === 'rest') { return REST | GFT; }
  var types = 0;
  if (/rest/.test(name)) { types |= REST; }
  if (/gft|groente/.test(name)) { types |= GFT; }
  if (/pmd|plastic/.test(name)) { types |= PMD; }
  if (/pap/.test(name)) { types |= PAPER; }
  return types;
}

// "2027-01-02=Tilburg: Rest|2027-01-08=Tilburg: Pmd" -> [{date, types}], one per bin
function parseSchedule(text) {
  var bins = {};
  String(text || '').split('|').forEach(function(entry) {
    var match = /^\s*(\d{4})-(\d\d)-(\d\d)=(.+)$/.exec(entry);
    if (!match) { return; }
    var date = Number(match[1] + match[2] + match[3]);
    var types = typesFrom(match[4]);
    if (!types) {
      console.log('Not one of the split bins, skipped: ' + match[4]);
      return;
    }
    if (date < today()) { return; }
    [[REST | GFT, 'a'], [PMD | PAPER, 'b']].forEach(function(bin) {
      var found = types & bin[0];
      if (!found) { return; }
      var key = date + bin[1];
      if (!bins[key]) { bins[key] = { id: key, date: date, types: 0 }; }
      bins[key].types |= found;
    });
  });
  return Object.keys(bins).sort().slice(0, MAX_ITEMS).map(function(key) {
    return bins[key];
  });
}

function errorText(result) {
  var code = result && result.code;
  var message = String(result && result.message || 'No answer');
  console.log('Home Assistant Bridge: ' + code + ' ' + message);
  if (code === 'PERMISSION_DENIED') { return 'Allow Home Assistant for Kliko in the Pebble app'; }
  if (code === 'AUTH_REQUIRED') { return 'Set up the Home Assistant Bridge plugin'; }
  if (code === 'PLUGIN_UNAVAILABLE' && /action|install|found/i.test(message)) {
    return 'Home Assistant Bridge plugin not found';
  }
  if (/404/.test(message)) { return SENSOR + ' not found'; }
  return 'Can\'t reach Home Assistant';
}

function fetchSchedule() {
  if (typeof Pebble.invokeAction !== 'function') {
    send({ STATUS: 'Update the Pebble app' });
    return;
  }
  Pebble.invokeAction({
    plugin: HA_PLUGIN,
    action: 'get_state',
    args: { entity_id: SENSOR }
  }).then(function(result) {
    if (!result || !result.ok) {
      send({ STATUS: errorText(result) });
      return;
    }
    var entity = JSON.parse(result.text);
    var attributes = entity.attributes || {};
    if (entity.state === 'unavailable' || entity.state === 'unknown' ||
        typeof attributes.schedule !== 'string') {
      // Keep what the watch already has.
      send({ STATUS: 'No schedule in Home Assistant yet' });
      return;
    }
    var items = parseSchedule(attributes.schedule);
    save(CACHE_KEY, items);
    send({
      PLACE: String(attributes.place || 'Tilburg').slice(0, 20),
      STATUS: 'No collections planned',
      SCHEDULE: items.map(function(item) {
        return item.date + ',' + item.types;
      }).join('|')
    });
    if (pinsWanted) { syncPins(items); }
  }).catch(function(e) {
    console.log('Reading the schedule failed: ' + e);
    send({ STATUS: 'Can\'t read the schedule' });
  });
}

// ---- Timeline pins ---------------------------------------------------------
function pinTime(date) {
  var p = parts(date);
  return new Date(p.y, p.m - 1, p.d - 1, PIN_HOUR, 0, 0);
}

function makePin(item) {
  var p = parts(item.date);
  var day = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'][new Date(p.y, p.m - 1, p.d).getDay()];
  var pin = {
    id: 'kliko-' + item.id,
    time: pinTime(item.date).toISOString(),
    layout: {
      type: 'genericPin',
      title: 'Kliko: ' + typeNames(item.types),
      body: 'Collection on ' + day + ' ' + two(p.d) + '/' + two(p.m),
      tinyIcon: 'system://images/NOTIFICATION_REMINDER'
    }
  };
  // Updating a pin without reminders removes the ones it had.
  if (remindWanted) {
    pin.reminders = [{
      time: pin.time,
      layout: {
        type: 'genericReminder',
        title: pin.layout.title,
        body: 'Collection tomorrow',
        tinyIcon: 'system://images/NOTIFICATION_REMINDER'
      }
    }];
  }
  return pin;
}

// Adds or updates the coming pins, and removes pins of collections that moved.
function syncPins(items) {
  if (typeof Pebble.insertTimelinePin !== 'function') {
    send({ PINS_STATE: PINS_UNSUPPORTED });
    return;
  }
  var now = Date.now();
  var known = load(PINS_KEY, {});
  var current = {};
  items.forEach(function(item) {
    var pin = makePin(item);
    var time = pinTime(item.date).getTime();
    if (time > now) {
      Pebble.insertTimelinePin(pin);
      current[pin.id] = time;
    }
  });
  Object.keys(known).forEach(function(id) {
    if (current[id]) { return; }
    if (known[id] > now) {
      Pebble.deleteTimelinePin(id);
    } else if (known[id] > now - 3 * 86400000) {
      current[id] = known[id];  // just passed: remember it, so switching off removes it too
    }
  });
  save(PINS_KEY, current);
  reportPins();
}

function removePins() {
  var known = load(PINS_KEY, {});
  if (typeof Pebble.deleteTimelinePin === 'function') {
    Object.keys(known).forEach(function(id) {
      Pebble.deleteTimelinePin(id);
    });
  }
  save(PINS_KEY, {});
  send({ PINS_STATE: PINS_OFF });
}

// Without the Timeline permission the phone ignores pins silently, so check.
function reportPins() {
  if (!Pebble.permissions || !Pebble.permissions.query) {
    send({ PINS_STATE: PINS_OK });
    return;
  }
  Pebble.permissions.query('Timeline').then(function(state) {
    send({ PINS_STATE: state === 'granted' ? PINS_OK : PINS_NO_PERMISSION });
  }, function() {
    send({ PINS_STATE: PINS_OK });
  });
}

// ---- Events ----------------------------------------------------------------
Pebble.addEventListener('ready', function() {
  send({ JS_READY: 1 });
});

Pebble.addEventListener('appmessage', function(e) {
  var payload = e.payload || {};
  if (typeof payload.PINS !== 'undefined') {
    // 0 = no pins, 1 = pins, 2 = pins with a reminder
    pinsWanted = Number(payload.PINS) >= 1;
    remindWanted = Number(payload.PINS) === 2;
    if (!pinsWanted) { removePins(); }
  }
  if (typeof payload.REQ_FETCH !== 'undefined') {
    fetchSchedule();  // also updates the pins
  } else if (pinsWanted) {
    syncPins(load(CACHE_KEY, []).filter(function(item) { return item.date >= today(); }));
  }
});