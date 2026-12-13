.pragma library

// What the widget makes of Omadrive's status file
// (~/.local/state/omadrive/status.json), which the app rewrites whenever
// something it shows changes, and every minute regardless.

// A file not rewritten for this long means Omadrive isn't running.
var staleMs = 150 * 1000

function parse(text) {
  try {
    var parsed = JSON.parse(String(text || ""))
    return parsed && typeof parsed === "object" && parsed.version === 1 ? parsed : null
  } catch (e) {
    return null
  }
}

function running(status, now) {
  return !!status && status.running === true && now - Number(status.updated || 0) < staleMs
}

// How long ago, in the words of a catalog: { key, count, value }, where value
// is the number to show (hours keep one decimal below ten).
function ago(ms, now) {
  var seconds = Math.max(0, (now - ms) / 1000)
  if (seconds < 60) return { key: "time.justNow", count: 0, value: 0 }
  var minutes = Math.floor(seconds / 60)
  if (minutes < 60) return { key: "time.minutes", count: minutes, value: minutes }
  var hours = seconds / 3600
  if (hours < 10) {
    var tenths = Math.floor(hours * 10) / 10
    // "1 hr", "1.5 hr": a whole number reads as one, a fraction as many.
    return { key: "time.hours", count: tenths === Math.floor(tenths) ? tenths : 2, value: tenths }
  }
  if (hours < 24) return { key: "time.hours", count: Math.floor(hours), value: Math.floor(hours) }
  var days = Math.floor(hours / 24)
  return { key: "time.days", count: days, value: days }
}

// A recent group's label: its file's name, or how many files.
function groupIsFile(group) {
  return !!group && Number(group.count) === 1
}
