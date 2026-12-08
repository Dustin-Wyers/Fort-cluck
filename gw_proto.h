// gw_proto.h - Fort Cluck alert link: Nucleo (sender) <-> ESP32 gateway.
//
// The SAME file is used by FortCluck (Nucleo), FortCluckGateway (ESP32) and
// the host test, so both ends always agree on the format. Keep the copies
// identical. No Arduino or FreeRTOS calls in here.
//
// Names use the kName / CamelCase style on purpose: ALL_CAPS names can clash
// with C library macros (LINE_MAX is one, in limits.h on the ESP32).
//
// One frame per line, plain ASCII, ending in '\n'. CRC-8 (poly 0x07) over
// everything before the '*', written as two hex digits:
//
//   Nucleo -> ESP32   A,<seq>,<U|D>,<text>*CC   alert: U = urgent (phone + Alexa),
//                                                D = digest (phone, low priority)
//                     H*CC                       hello: "what did you deliver last?"
//   ESP32 -> Nucleo   K,<seq>*CC                 delivered (or delivered before)
//                     S,<last>*CC                sync: last seq delivered; continue at last+1
//
// Exactly-once delivery, even when either side resets or the link drops lines:
//   * The ESP32 keeps the last seq it delivered in flash. It posts an alert only
//     if seq == last + 1. seq <= last is a resend: ACK it, post nothing.
//     Anything else gets an S reply so the Nucleo can re-number.
//   * The Nucleo keeps every alert in its outbox until it is ACKed, sends the
//     oldest one, and resends it when no ACK arrives in time (store-and-forward).
//   * After the Nucleo boots it says H first and numbers its alerts after the
//     ESP32's last delivered seq.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace gw {

const size_t kTextMax = 63;   // alert text characters
const size_t kLineMax = 96;   // longest frame incl. CRC and terminator

inline uint8_t crc8(const char* s, size_t n) {
  uint8_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= (uint8_t)s[i];
    for (int b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
  }
  return c;
}

// Append "*CC" to the len-byte body already in out. Returns the frame length, 0 if it didn't fit.
inline size_t seal(char* out, size_t cap, size_t len) {
  if (len + 4 > cap) return 0;
  snprintf(out + len, cap - len, "*%02X", crc8(out, len));
  return len + 3;
}

inline size_t buildAlert(char* out, size_t cap, uint32_t seq, bool urgent, const char* text) {
  int n = snprintf(out, cap, "A,%lu,%c,", (unsigned long)seq, urgent ? 'U' : 'D');
  if (n < 0 || (size_t)n + 4 > cap) return 0;
  size_t len = (size_t)n;
  for (size_t i = 0; text[i] && i < kTextMax && len + 4 < cap; i++) {
    char ch = text[i];
    // keep frames parseable and the ESP32's JSON simple
    if (ch == ',' || ch == '*' || ch == '"' || ch == '\\' || ch < ' ' || ch > '~') ch = ' ';
    out[len++] = ch;
  }
  out[len] = 0;
  return seal(out, cap, len);
}

inline size_t buildHello(char* out, size_t cap) {
  if (cap < 5) return 0;
  out[0] = 'H';
  out[1] = 0;
  return seal(out, cap, 1);
}

// type 'K' (ack) or 'S' (sync)
inline size_t buildReply(char* out, size_t cap, char type, uint32_t seq) {
  int n = snprintf(out, cap, "%c,%lu", type, (unsigned long)seq);
  if (n < 0 || (size_t)n + 4 > cap) return 0;
  return seal(out, cap, (size_t)n);
}

struct Frame {
  char     type;                  // 'A', 'H', 'K' or 'S'
  uint32_t seq;                   // A, K: the alert; S: last delivered
  bool     urgent;                // A only
  char     text[kTextMax + 1];    // A only
};

// Parse one line (without the '\n'). False if the CRC or the format is wrong.
inline bool parse(const char* line, Frame& f) {
  const char* star = strrchr(line, '*');
  if (!star || star[1] == 0 || star[2] == 0 || star[3] != 0) return false;
  size_t body = (size_t)(star - line);
  char hex[3] = { star[1], star[2], 0 };
  char* end = NULL;
  unsigned long c = strtoul(hex, &end, 16);
  if (*end != 0 || c != crc8(line, body)) return false;

  f.type = line[0];
  f.seq = 0;
  f.urgent = false;
  f.text[0] = 0;
  if (f.type == 'H') return body == 1;
  if (body < 3 || line[1] != ',') return false;
  const char* p = line + 2;
  unsigned long seq = strtoul(p, &end, 10);
  if (end == p) return false;
  f.seq = (uint32_t)seq;
  if (f.type == 'K' || f.type == 'S') return end == star;
  if (f.type != 'A' || *end != ',') return false;
  p = end + 1;
  if ((*p != 'U' && *p != 'D') || p[1] != ',') return false;
  f.urgent = (*p == 'U');
  p += 2;
  size_t tl = (size_t)(star - p);
  if (tl > kTextMax) tl = kTextMax;
  memcpy(f.text, p, tl);
  f.text[tl] = 0;
  return true;
}

// ---------------------------------------------------------------------------
// Nucleo side: the outbox and the send/resend/sync rules. Time comes in as
// milliseconds so this runs the same on the board and in the host test.
// ---------------------------------------------------------------------------
class Sender {
 public:
  static const uint8_t kCap = 16;

  uint32_t delivered = 0;   // alerts ACKed
  uint32_t resends   = 0;   // frames sent again after an ACK timeout
  uint32_t dropped   = 0;   // alerts thrown away because the outbox was full
  uint32_t badLines  = 0;   // lines with a bad CRC or format
  uint32_t lastAcked = 0;

  void begin(uint32_t ackTimeoutMs, uint32_t helloEveryMs) {
    ackTimeout_ = ackTimeoutMs;
    helloEvery_ = helloEveryMs;
    count_ = 0;
    nextSeq_ = 1;             // provisional until the first S
    synced_ = false;
    inFlight_ = false;
    helloSent_ = false;
  }

  // Queue an alert. When full, the oldest digest goes first (urgent ones are
  // kept as long as possible). Returns false if something had to be dropped.
  bool submit(bool urgent, const char* text) {
    bool ok = true;
    if (count_ == kCap) {
      uint8_t victim = 0;
      for (uint8_t i = 0; i < count_; i++) {
        if (!q_[i].urgent) { victim = i; break; }
      }
      if (victim == 0) {
        inFlight_ = false;                    // dropping the one on the wire: the gateway may
        removeAt(0);                          // have it, so leave any gap to the S reply
      } else {
        removeAt(victim);                     // never sent: close the gap in the numbering
        for (uint8_t i = victim; i < count_; i++) q_[i].seq--;
        nextSeq_--;
      }
      dropped++;
      ok = false;
    }
    Item& it = q_[count_++];
    it.seq = nextSeq_++;
    it.urgent = urgent;
    strncpy(it.text, text, kTextMax);
    it.text[kTextMax] = 0;
    return ok;
  }

  // Call often. Returns true and fills `line` (no '\n') when something should go out now.
  bool poll(uint32_t nowMs, char* line, size_t cap) {
    if (!synced_) {
      if (helloSent_ && nowMs - lastHello_ < helloEvery_) return false;
      helloSent_ = true;
      lastHello_ = nowMs;
      return buildHello(line, cap) > 0;
    }
    if (count_ == 0) return false;
    if (inFlight_ && nowMs - sentAt_ < ackTimeout_) return false;
    if (inFlight_) {
      resends++;
      waiting_ = true;            // an ACK is overdue: the gateway may be down
    }
    inFlight_ = true;
    sentAt_ = nowMs;
    return buildAlert(line, cap, q_[0].seq, q_[0].urgent, q_[0].text) > 0;
  }

  // Feed every received line. Returns 'K' when an alert was confirmed,
  // 'S' after a sync, 0 otherwise.
  char onLine(const char* line) {
    Frame f;
    if (!parse(line, f)) { badLines++; return 0; }
    if (f.type == 'K') {
      if (count_ > 0 && q_[0].seq == f.seq) {
        lastAcked = f.seq;
        delivered++;
        removeAt(0);
        inFlight_ = false;
        waiting_ = false;
        return 'K';
      }
      return 0;                   // a late ACK for something already confirmed
    }
    if (f.type == 'S') {
      uint32_t last = f.seq;
      if (!synced_) {
        renumber(last + 1);       // fresh boot: our alerts come after the gateway's last
        synced_ = true;
      } else {
        while (count_ > 0 && q_[0].seq <= last) {   // delivered, but the ACK was lost
          lastAcked = q_[0].seq;
          delivered++;
          removeAt(0);
        }
        if (count_ > 0 && q_[0].seq != last + 1) renumber(last + 1);  // gateway lost its memory
        if (count_ == 0) nextSeq_ = last + 1;
      }
      inFlight_ = false;          // send the head again right away
      waiting_ = false;
      return 'S';
    }
    return 0;
  }

  uint8_t  pending() const { return count_; }
  bool     synced()  const { return synced_; }
  bool     waiting() const { return waiting_; }   // head is overdue for an ACK
  uint32_t headSeq() const { return count_ ? q_[0].seq : 0; }
  const char* textAt(uint8_t i) const { return i < count_ ? q_[i].text : ""; }   // for tests

 private:
  struct Item { uint32_t seq; bool urgent; char text[kTextMax + 1]; };
  Item     q_[kCap];
  uint8_t  count_ = 0;
  uint32_t nextSeq_ = 1;
  bool     synced_ = false, inFlight_ = false, helloSent_ = false, waiting_ = false;
  uint32_t sentAt_ = 0, lastHello_ = 0;
  uint32_t ackTimeout_ = 8000, helloEvery_ = 3000;

  void removeAt(uint8_t i) {
    for (uint8_t j = i; j + 1 < count_; j++) q_[j] = q_[j + 1];
    count_--;
  }
  void renumber(uint32_t from) {
    for (uint8_t i = 0; i < count_; i++) q_[i].seq = from++;
    nextSeq_ = from;
    inFlight_ = false;
  }
};

// ---------------------------------------------------------------------------
// ESP32 side: what to do with an incoming alert. `last` must be kept in flash
// by the caller (it is what makes resends after a reset harmless).
// ---------------------------------------------------------------------------
enum Decision { Duplicate, Deliver, OutOfOrder };

inline Decision decide(uint32_t last, const Frame& f) {
  if (f.seq <= last) return Duplicate;      // already posted: ACK again, post nothing
  if (f.seq == last + 1) return Deliver;
  return OutOfOrder;                      // reply S so the Nucleo re-numbers
}

}  // namespace gw
