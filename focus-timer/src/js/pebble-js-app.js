// Focus Timer - timeline pin bridge (adapted from coredevices/pebble-timer)
// Rebble/CoreApp timeline API (the old timeline-api.getpebble.com is shut down).
var API_URL_ROOT = 'https://timeline-api.rebble.io/';

var timerPIN = {
  id: '',
  time: '',
  layout: {
    type: 'weatherPin',
    title: 'Timer complete',
    subtitle: '00:00',
    tinyIcon: 'system://images/ALARM_CLOCK',
    largeIcon: 'system://images/ALARM_CLOCK',
    locationName: ' ',
    backgroundColor: '#55AAFF'
  },
  actions: [
    { title: 'Open Focus Timer', type: 'openWatchApp', launchCode: 10 }
  ]
};

function timelineRequest(pin, type, callback) {
  var url = API_URL_ROOT + 'v1/user/pins/' + pin.id;
  var xhr = new XMLHttpRequest();
  xhr.onload = function () { callback(this.responseText); };
  xhr.open(type, url);
  Pebble.getTimelineToken(function (token) {
    xhr.setRequestHeader('Content-Type', 'application/json');
    xhr.setRequestHeader('X-User-Token', '' + token);
    xhr.send(JSON.stringify(pin));
  }, function (error) { console.log('timeline token error: ' + error); });
}

function insertUserPin(pin, callback) { timelineRequest(pin, 'PUT', callback); }
function deleteUserPin(pin, callback) { timelineRequest(pin, 'DELETE', callback); }

Pebble.addEventListener('appmessage', function (e) {
  if (!e.payload || !e.payload.hasOwnProperty('KEY_DURATION')) return;
  if (typeof Pebble.getTimelineToken !== 'function') return;
  timerPIN.id = String(e.payload.KEY_UNIQUEID);
  var tot = Math.floor((e.payload.KEY_TOTAL_TIME || 0) / 60);
  var hr = Math.floor(tot / 60);
  var min = tot % 60;
  timerPIN.layout.subtitle = (hr < 10 ? '0' + hr : '' + hr) + ':' + (min < 10 ? '0' + min : '' + min);
  if (e.payload.KEY_DURATION > 0) {
    var d = new Date(Date.now() + e.payload.KEY_DURATION * 1000);
    timerPIN.time = d.toISOString();
    insertUserPin(timerPIN, function (r) { console.log('pin sent: ' + r); });
  } else {
    deleteUserPin(timerPIN, function (r) { console.log('pin deleted: ' + r); });
  }
});

Pebble.addEventListener('ready', function () { console.log('Focus Timer JS ready'); });
