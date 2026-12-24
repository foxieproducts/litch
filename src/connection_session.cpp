#include "modules/connection_session.hpp"
#include "modules/ble_ota_chunk_queue.hpp"

#include <algorithm>

#include "modules/home_state_wire_codec.hpp"
#include "modules/owner_pairing_session_wire.hpp"
#include "modules/settings_state_wire_codec.hpp"
#include <cstring>

#include "fxc/byte_order.hpp"
#include "fxc/checksum.hpp"
#include "fxc/millis.hpp"

namespace modules {
namespace wire = connection_session_codec;

namespace {
ConnectionSession::Result SessionResult(fxc::ObjectTransferResult result) {
    using Status = fxc::ObjectTransferResult;
    using Result = ConnectionSession::Result;
    switch (result) {
    case Status::Ok: return Result::Ok;
    case Status::StaleToken: return Result::StaleGeneration;
    case Status::Inactive: return Result::Inactive;
    case Status::Malformed: return Result::Malformed;
    case Status::Unexpected: return Result::Unexpected;
    case Status::Conflict: return Result::Conflict;
    case Status::NoCapacity: return Result::NoCapacity;
    case Status::NotReady: return Result::NotReady;
    }
    return Result::Unexpected;
}

ConnectionSession::ObjectCommand ToCommand(const fxc::ObjectPacketView& packet) {
    return {ConnectionSession::LITCHCRAFT_OBJECT_TOPIC, packet.token,
            packet.sequence, packet.opcode, packet.body, packet.ingressOrdinal};
}
} // namespace

static_assert(size_t(ConnectionSession::OBJECT_CAPACITY) *
                  BleOtaChunkQueue::MAX_CHUNK_BYTES +
                  BleOtaChunkQueue::MAX_CHUNK_BYTES <=
              BleOtaChunkQueue::GUARANTEED_PAYLOAD_BYTES,
              "Every Object lease plus one raw record must fit the shared byte arena");

bool ConnectionSession::Begin(const uint32_t generation,
                              const uint64_t bootNonce,
                              const uint16_t packetMaximum,
                              const uint16_t orderedTopic) {
    if (generation == 0U || bootNonce == 0U || orderedTopic == 0U ||
        packetMaximum < wire::MIN_PACKET_BYTES ||
        packetMaximum > REVERSE_OBJECT_PACKET_BYTES) {
        return false;
    }
    m_generation = generation;
    m_bootNonce = bootNonce;
    m_packetMaximum = packetMaximum;
    m_orderedTopic = orderedTopic;
    m_states.Clear();
    ResetNegotiation();
    return true;
}

void ConnectionSession::End(const uint32_t generation) {
    if (generation != m_generation) return;
    if (m_streamToken != 0U) (void)m_orderedWindow.Retire(m_streamToken);
    m_state = State::Inactive;
    m_connectionToken = 0U;
    m_streamToken = 0U;
    m_orderedMaximumBody = 0U;
    m_objects.Reset();
    m_replies.Reset();
    m_objectStreamBusy = false;
    m_lastClosedToken = 0U;
    m_reverseObjectOpenSentAtMs = 0U;
    m_lifecycleCount = 0U;
    m_progress = {};
    m_objectProgress = {};
    m_checkpoint = {};
    m_outcome = {};
    m_states.Clear();
    m_selectedOutput = SelectedOutput::None;
}

void ConnectionSession::Update(const uint32_t generation) {
    if (generation != m_generation || m_state == State::Inactive) {
        return;
    }
    if (m_state == State::Active) {
        if (m_states.Token() == 0U &&
            (m_stateOpenSentAtMs == 0U ||
             static_cast<uint32_t>(fxc::Millis() - m_stateOpenSentAtMs) >=
                 2000U)) {
            (void)QueueStateOpen();
        }
        if (m_replies.Token() == 0U &&
            (m_reverseObjectOpenSentAtMs == 0U ||
             static_cast<uint32_t>(fxc::Millis() -
                                   m_reverseObjectOpenSentAtMs) >= 2000U)) {
            (void)QueueReverseObjectOpen();
        }
        m_replies.Update(fxc::Millis());
        return;
    }
    if (static_cast<uint32_t>(fxc::Millis() - m_startedAtMs) >=
        NEGOTIATION_TIMEOUT_MS) {
        ResetNegotiation();
    }
}

bool ConnectionSession::PublishState(const uint8_t code,
                                     const uint32_t revision,
                                     const uint8_t* const body,
                                     const size_t size) {
    return m_states.Publish(code, revision, body, size);
}

bool ConnectionSession::StateOutputAllowed(const uint8_t code) const {
    return m_productAccess || code == RUNTIME_HEALTH_STATE_CODE ||
        (code >= owner_pairing_session_wire::STATUS_CODE &&
         code <= owner_pairing_session_wire::IDENTITY_HIGH_CODE);
}

void ConnectionSession::SetProductAccess(const bool allowed) {
    if (m_productAccess == allowed) return;
    m_productAccess = allowed;
    if (allowed) return;
    // A retained Checkpoint may predate revocation. Keep its delivery receipt,
    // but never disclose a protected domain revision/digest through it.
    if (m_checkpoint.size >= wire::HEADER_BYTES + 8U) {
        std::fill_n(m_checkpoint.bytes.begin() + wire::HEADER_BYTES, 8U, 0U);
    }
    if (m_selectedOutput == SelectedOutput::ReverseObject ||
        (m_selectedOutput == SelectedOutput::State &&
         !StateOutputAllowed(m_states.SelectedCode()))) {
        m_selectedOutput = SelectedOutput::None;
        m_states.CancelSelection();
        m_replies.CancelSelection();
    }
}

bool ConnectionSession::HasBulkReverseObject() const {
    return m_replies.HasBulk(ReverseAccess());
}

bool ConnectionSession::PublishReverseObject(
    const uint8_t code, const uint32_t request, const uint8_t* const body,
    const size_t size, const bool bulk) {
    return m_state == State::Active &&
        m_replies.Publish(code, request, body, size, bulk, ReverseAccess());
}

ConnectionSession::Result ConnectionSession::Ingress(
    const uint32_t generation, const uint8_t* const bytes, const size_t size,
    ObjectCommand* const object, const uint32_t ingressOrdinal) {
    if (object != nullptr) *object = {};
    if (generation != m_generation) return Result::StaleGeneration;
    if (m_state == State::Inactive) return Result::Inactive;
    wire::PacketView packet;
    const auto encoded = fxc::ConstByteSpan(bytes, size);
    if (wire::Codec::Decode(encoded, packet, m_packetMaximum) !=
        wire::Error::None) {
        return Result::Malformed;
    }
    if (packet.header.kind == wire::Kind::Control) {
        return HandleControl(packet, encoded);
    }
    if (packet.header.kind == wire::Kind::Object) {
        if (m_state != State::Active || m_objects.Token() == 0U || object == nullptr)
            return Result::Unexpected;
        fxc::ObjectPacketView view;
        const auto result = m_objects.Receive(encoded, ingressOrdinal, view);
        // A duplicate can be acknowledged without dispatching it a second time.
        if (view.sequence != 0U) *object = ToCommand(view);
        return SessionResult(result);
    }
    if (m_state != State::Active || m_streamToken == 0U ||
        packet.header.kind != wire::Kind::Ordered ||
        packet.header.token != m_streamToken || size > INTERACTIVE_PACKET_BYTES ||
        packet.body.Size() > m_orderedMaximumBody) {
        return Result::Unexpected;
    }
    switch (m_orderedWindow.Ingress(packet.header.token,
                                    packet.header.sequence, encoded)) {
    case Window::Result::Ok:
    case Window::Result::Duplicate:
    case Window::Result::AlreadyConfirmed:
        (void)PublishProgress();
        return Result::Ok;
    case Window::Result::ChangedDuplicate:
        return Result::Conflict;
    case Window::Result::OutsideWindow:
        (void)PublishProgress();
        return Result::NoCapacity;
    default:
        return Result::Unexpected;
    }
}

uint16_t ConnectionSession::TakeRequestedObjectReceipt() {
    return m_objects.TakeRequestedReceipt();
}

ConnectionSession::Result ConnectionSession::AcceptObject(
    const uint32_t streamToken, const uint32_t sequence,
    const bool retainCredit) {
    if (m_state != State::Active) return Result::StaleGeneration;
    const auto result = m_objects.Accept(streamToken, sequence, retainCredit);
    if (result == fxc::ObjectTransferResult::Ok) (void)PublishObjectProgress();
    return SessionResult(result);
}

void ConnectionSession::RejectObject(const uint32_t streamToken,
                                     const uint32_t sequence) {
    m_objects.Reject(streamToken, sequence);
}

bool ConnectionSession::PeekPendingObject(ObjectCommand& object) const {
    object = {};
    fxc::ObjectPacketView view;
    if (m_state != State::Active || !m_objects.PeekPending(view)) return false;
    object = ToCommand(view);
    return true;
}

void ConnectionSession::ReturnObjectCredit(const uint32_t streamToken) {
    if (m_state == State::Active && m_objects.ReturnCredit(streamToken))
        (void)PublishObjectProgress();
}

bool ConnectionSession::PeekOutput(const uint32_t generation,
                                   uint8_t* const out,
                                   const size_t capacity,
                                   size_t& outSize) {
    outSize = 0U;
    if (generation != m_generation || m_state == State::Inactive ||
        out == nullptr) {
        return false;
    }
    if (m_selectedOutput == SelectedOutput::ReverseObject &&
        SelectStateOutputWithinBurst()) {
        // A failed notify leaves the bulk packet selected. Keep it retained,
        // but let queried State use its bounded share of the next openings.
        m_replies.CancelSelection();
        m_selectedOutput = SelectedOutput::State;
    }
    if (m_selectedOutput == SelectedOutput::None) {
        if (m_lifecycleCount != 0U) {
            m_selectedOutput = SelectedOutput::Lifecycle;
        } else if (m_outcome.pending) {
            m_selectedOutput = SelectedOutput::Outcome;
        } else if (m_checkpoint.pending) {
            // A completed ordered command's Checkpoint is its authoritative
            // app-visible receipt. Send it before the redundant window
            // Progress packet so a 30 ms iOS link does not add one full
            // connection event to every interactive acknowledgement.
            m_selectedOutput = SelectedOutput::Checkpoint;
        } else if (m_progress.pending) {
            m_selectedOutput = SelectedOutput::Progress;
        } else if (m_objectProgress.pending) {
            m_selectedOutput = SelectedOutput::ObjectProgress;
        } else if (SelectStateOutputWithinBurst()) {
            m_selectedOutput = SelectedOutput::State;
        } else if (SelectNextReverseObjectOutput()) {
            m_selectedOutput = SelectedOutput::ReverseObject;
        } else {
            // Without eligible bulk, continue State service without resetting
            // either rotation. A Query re-arms keys, never their place in line.
            m_states.ResetBurst();
            if (!SelectStateOutputWithinBurst()) return false;
            m_selectedOutput = SelectedOutput::State;
        }
    }
    switch (m_selectedOutput) {
    case SelectedOutput::Lifecycle:
        return CopyOutput(m_lifecycle[m_lifecycleHead], out, capacity, outSize);
    case SelectedOutput::Outcome:
        return CopyOutput(m_outcome, out, capacity, outSize);
    case SelectedOutput::Progress:
        return CopyOutput(m_progress, out, capacity, outSize);
    case SelectedOutput::ObjectProgress:
        return CopyOutput(m_objectProgress, out, capacity, outSize);
    case SelectedOutput::ReverseObject:
        return CopyReverseObject(out, capacity, outSize);
    case SelectedOutput::Checkpoint:
        return CopyOutput(m_checkpoint, out, capacity, outSize);
    case SelectedOutput::State:
        return m_states.Copy(out, capacity, outSize,
            [this](uint8_t code) { return StateOutputAllowed(code); });
    case SelectedOutput::None:
        return false;
    }
    return false;
}

void ConnectionSession::AcceptOutput(const uint32_t generation) {
    if (generation != m_generation) return;
    switch (m_selectedOutput) {
    case SelectedOutput::Lifecycle:
        m_lifecycle[m_lifecycleHead] = {};
        m_lifecycleHead = static_cast<uint8_t>((m_lifecycleHead + 1U) % 2U);
        if (m_lifecycleCount != 0U) --m_lifecycleCount;
        break;
    case SelectedOutput::Outcome:
        m_outcome.pending = false;
        break;
    case SelectedOutput::Progress:
        m_progress.pending = false;
        break;
    case SelectedOutput::ObjectProgress:
        m_objectProgress.pending = false;
        break;
    case SelectedOutput::ReverseObject:
        m_replies.AcceptOutput(fxc::Millis());
        m_states.ResetBurst();
        break;
    case SelectedOutput::Checkpoint:
        m_checkpoint.pending = false;
        break;
    case SelectedOutput::State:
        m_states.Accept();
        break;
    case SelectedOutput::None:
        break;
    }
    m_selectedOutput = SelectedOutput::None;
}

ConnectionSession::Result ConnectionSession::BeginNext(OrderedCommand& out) {
    out = {};
    if (m_state != State::Active || m_streamToken == 0U) {
        return Result::Inactive;
    }
    Window::Command command;
    const auto result = m_orderedWindow.BeginNext(m_streamToken, command);
    if (result == Window::Result::NotReady) return Result::NotReady;
    if (result != Window::Result::Ok) return Result::Unexpected;
    wire::PacketView packet;
    if (wire::Codec::Decode(command.payload, packet, m_packetMaximum) !=
        wire::Error::None || packet.header.kind != wire::Kind::Ordered ||
        packet.header.token != command.streamToken ||
        packet.header.sequence != command.sequence) {
        return Result::Malformed;
    }
    out.topic = m_orderedTopic;
    out.streamToken = command.streamToken;
    out.sequence = command.sequence;
    out.opcode = packet.header.code;
    out.body = packet.body;
    return Result::Ok;
}

bool ConnectionSession::ReadApplying(OrderedCommand& out) const {
    out = {};
    if (m_state != State::Active || m_streamToken == 0U) return false;
    Window::Command command;
    if (!m_orderedWindow.ReadApplying(m_streamToken, command)) return false;
    wire::PacketView packet;
    if (wire::Codec::Decode(command.payload, packet, m_packetMaximum) != wire::Error::None ||
        packet.header.kind != wire::Kind::Ordered || packet.header.token != command.streamToken ||
        packet.header.sequence != command.sequence) return false;
    out = {m_orderedTopic, command.streamToken, command.sequence, packet.header.code, packet.body};
    return true;
}

ConnectionSession::Result ConnectionSession::Complete(
    const uint32_t streamToken, const uint32_t sequence,
    const Window::Outcome outcome, const uint32_t domainRevision,
    const uint32_t domainDigest) {
    if (m_state != State::Active || streamToken != m_streamToken) {
        return Result::StaleGeneration;
    }
    if (m_orderedWindow.Complete(streamToken, sequence, outcome) !=
        Window::Result::Ok) {
        return Result::Unexpected;
    }
    (void)PublishProgress();
    (void)PublishCheckpoint(domainRevision, domainDigest);
    if (outcome.disposition != Window::Disposition::Applied) {
        (void)PublishOutcome(sequence, outcome);
    }
    return Result::Ok;
}

void ConnectionSession::ResetNegotiation() {
    if (m_streamToken != 0U) (void)m_orderedWindow.Retire(m_streamToken);
    m_state = State::AwaitHello;
    m_clientNonce = 0U;
    m_connectionToken = 0U;
    m_streamToken = 0U;
    m_orderedMaximumBody = 0U;
    m_objects.Reset();
    m_replies.Reset();
    m_objectStreamBusy = false;
    m_lastClosedToken = 0U;
    m_stateOpenSentAtMs = 0U;
    m_reverseObjectOpenSentAtMs = 0U;
    m_lastOpenRequest = 0U;
    m_lastOpenSize = 0U;
    m_lastOpenedSize = 0U;
    m_startedAtMs = fxc::Millis();
    m_lifecycleHead = 0U;
    m_lifecycleCount = 0U;
    m_progress = {};
    m_objectProgress = {};
    m_checkpoint = {};
    m_outcome = {};
    m_states.Unbind();
    m_selectedOutput = SelectedOutput::None;
}

uint32_t ConnectionSession::AllocateToken() {
    if (m_nextToken == 0U || (m_nextToken & 0x80000000U) != 0U) return 0U;
    return m_nextToken++;
}

ConnectionSession::Result ConnectionSession::HandleControl(
    const wire::PacketView& packet, const fxc::ConstByteSpan encoded) {
    switch (static_cast<wire::Control>(packet.header.code)) {
    case wire::Control::Hello:
        return HandleHello(packet, encoded);
    case wire::Control::Ready:
        return HandleReady(packet);
    case wire::Control::Open:
        return HandleOpen(packet, encoded);
    case wire::Control::Opened:
        return HandleOpened(packet);
    case wire::Control::Progress:
        return HandleReverseObjectProgress(packet);
    case wire::Control::Query:
        return HandleQuery(packet);
    case wire::Control::Confirm:
        return HandleConfirm(packet);
    case wire::Control::Close:
        return HandleClose(packet);
    case wire::Control::Heartbeat:
        return m_state == State::Active &&
                       packet.header.token == m_connectionToken
                   ? Result::Ok
                   : Result::Unexpected;
    default:
        return Result::Unexpected;
    }
}

ConnectionSession::Result ConnectionSession::HandleHello(
    const wire::PacketView& packet, const fxc::ConstByteSpan encoded) {
    const uint64_t clientNonce = fxc::ReadU64LE(packet.body.Data());
    if (m_state != State::AwaitHello) {
        if (m_state != State::AwaitReady) return Result::Unexpected;
        if (clientNonce != m_clientNonce || encoded.Size() != m_hello.size() ||
            !std::equal(encoded.Data(), encoded.Data() + encoded.Size(),
                        m_hello.begin())) {
            return Result::Conflict;
        }
        wire::PacketView welcome;
        wire::PacketView identity;
        if (wire::Codec::Decode({m_welcome.data(), m_welcome.size()}, welcome,
                                m_packetMaximum) != wire::Error::None ||
            wire::Codec::Decode({m_identity.data(), m_identity.size()}, identity,
                                m_packetMaximum) != wire::Error::None ||
            !QueueLifecycle(welcome) || !QueueLifecycle(identity)) {
            return Result::NoCapacity;
        }
        return Result::Ok;
    }
    const uint16_t peerMaximum = fxc::ReadU16LE(packet.body.Data() + 8U);
    m_packetMaximum = std::min(m_packetMaximum, peerMaximum);
    m_connectionToken = AllocateToken();
    if (m_connectionToken == 0U) return Result::NoCapacity;
    m_clientNonce = clientNonce;
    std::copy_n(encoded.Data(), encoded.Size(), m_hello.begin());

    std::array<uint8_t, 10U> body{};
    fxc::WriteU64LE(clientNonce, body.data());
    fxc::WriteU16LE(m_packetMaximum, body.data() + 8U);
    const wire::PacketView welcome{{wire::Kind::Control,
                                    uint8_t(wire::Control::Welcome),
                                    m_connectionToken, 0U},
                                   {body.data(), body.size()}};
    size_t size = 0U;
    if (wire::Codec::Encode(welcome, {m_welcome.data(), m_welcome.size()},
                            size) != wire::Error::None ||
        size != m_welcome.size() || !QueueLifecycle(welcome)) {
        return Result::NoCapacity;
    }

    fxc::WriteU64LE(m_bootNonce, body.data());
    fxc::WriteU16LE(FEATURE_ORDERED | FEATURE_STATE | FEATURE_OBJECT |
                        FEATURE_REVERSE_OBJECT | FEATURE_STORE_GUARD_EPOCH | FEATURE_ORDERED_MODE,
                    body.data() + 8U);
    const wire::PacketView identity{{wire::Kind::Control,
                                     uint8_t(wire::Control::Identity),
                                     m_connectionToken, 0U},
                                    {body.data(), body.size()}};
    if (wire::Codec::Encode(identity, {m_identity.data(), m_identity.size()},
                            size) != wire::Error::None ||
        size != m_identity.size() || !QueueLifecycle(identity)) {
        return Result::NoCapacity;
    }
    m_state = State::AwaitReady;
    return Result::Ok;
}

ConnectionSession::Result ConnectionSession::HandleReady(
    const wire::PacketView& packet) {
    if ((m_state != State::AwaitReady && m_state != State::Active) ||
        packet.header.token != m_connectionToken) {
        return Result::Unexpected;
    }
    std::array<uint8_t, INTERACTIVE_PACKET_BYTES * 3U> transcript{};
    std::copy(m_hello.begin(), m_hello.end(), transcript.begin());
    std::copy(m_welcome.begin(), m_welcome.end(),
              transcript.begin() + INTERACTIVE_PACKET_BYTES);
    std::copy(m_identity.begin(), m_identity.end(),
              transcript.begin() + INTERACTIVE_PACKET_BYTES * 2U);
    const uint32_t expected = fxc::Crc32(transcript.data(), transcript.size());
    if (fxc::ReadU32LE(packet.body.Data()) != expected) return Result::Conflict;
    const wire::PacketView activated{{wire::Kind::Control,
                                      uint8_t(wire::Control::Activated),
                                      m_connectionToken, 0U},
                                     packet.body};
    if (!QueueLifecycle(activated)) return Result::NoCapacity;
    m_state = State::Active;
    (void)QueueStateOpen();
    return Result::Ok;
}

ConnectionSession::Result ConnectionSession::HandleOpen(
    const wire::PacketView& packet, const fxc::ConstByteSpan encoded) {
    if (m_state != State::Active || packet.header.token != m_connectionToken) {
        return Result::Unexpected;
    }
    if (packet.header.sequence == m_lastOpenRequest) {
        if (encoded.Size() != m_lastOpenSize ||
            !std::equal(encoded.Data(), encoded.Data() + encoded.Size(),
                        m_lastOpen.begin())) {
            return Result::Conflict;
        }
        if (m_lastClosedToken != 0U &&
            m_lastOpenedSize >= wire::HEADER_BYTES + 4U &&
            fxc::ReadU32LE(m_lastOpened.data() + wire::HEADER_BYTES) ==
                m_lastClosedToken) {
            return Result::Unexpected;
        }
        wire::PacketView prior;
        if (wire::Codec::Decode(
                {m_lastOpened.data(), m_lastOpenedSize}, prior,
                m_packetMaximum) != wire::Error::None ||
            !QueueLifecycle(prior)) {
            return Result::NoCapacity;
        }
        return Result::Ok;
    }
    if (packet.header.sequence < m_lastOpenRequest) return Result::Unexpected;
    // A new Open must be able to expose its reply before allocating authority.
    // Exact retries above can still reuse an already queued lifecycle reply.
    if (m_lifecycleCount >= 2U) return Result::NoCapacity;
    const auto* const body = packet.body.Data();
    const uint16_t topic = fxc::ReadU16LE(body);
    const uint8_t lane = body[2U];
    const uint8_t requestedCapacity = body[3U];
    const uint16_t requestedBody = fxc::ReadU16LE(body + 4U);
    uint16_t status = 0U;
    uint32_t streamToken = 0U;
    uint16_t maximumBody = 0U;
    uint8_t capacity = 0U;
    const bool ordered = topic == m_orderedTopic && lane == 0U;
    const bool object = topic == LITCHCRAFT_OBJECT_TOPIC && lane == 1U;
    if (!ordered && !object) {
        status = REFUSED_UNSUPPORTED_TOPIC;
    } else if ((ordered && m_streamToken != 0U) ||
               (object && m_objects.Token() != 0U)) {
        status = REFUSED_STREAM_BUSY;
    } else {
        streamToken = AllocateToken();
        maximumBody = std::min<uint16_t>(requestedBody,
            object ? std::min<size_t>(m_packetMaximum,
                                     OBJECT_PACKET_BYTES) - wire::HEADER_BYTES
                   : INTERACTIVE_PACKET_BYTES - wire::HEADER_BYTES);
        capacity = std::min<uint8_t>(requestedCapacity,
            object ? OBJECT_CAPACITY : ORDERED_CAPACITY);
        if (streamToken == 0U || capacity == 0U || maximumBody == 0U ||
            (ordered && !m_orderedWindow.Start(streamToken, capacity)) ||
            (object && !m_objects.Start(streamToken, capacity, maximumBody, m_packetMaximum))) {
            status = REFUSED_STREAM_BUSY;
            streamToken = 0U;
            maximumBody = 0U;
            capacity = 0U;
        } else if (ordered) {
            m_streamToken = streamToken;
            m_orderedMaximumBody = maximumBody;
        }
    }
    std::array<uint8_t, 10U> responseBody{};
    fxc::WriteU32LE(streamToken, responseBody.data());
    fxc::WriteU16LE(maximumBody, responseBody.data() + 4U);
    responseBody[6U] = capacity;
    responseBody[7U] = lane;
    fxc::WriteU16LE(status, responseBody.data() + 8U);
    const wire::PacketView opened{{wire::Kind::Control,
                                   uint8_t(wire::Control::Opened),
                                   m_connectionToken, packet.header.sequence},
                                  {responseBody.data(), responseBody.size()}};
    if (!QueueLifecycle(opened)) return Result::NoCapacity;
    size_t openedSize = 0U;
    if (wire::Codec::Encode(
            opened, {m_lastOpened.data(), m_lastOpened.size()},
            openedSize) != wire::Error::None || openedSize > UINT8_MAX) {
        return Result::Unexpected;
    }
    m_lastOpenedSize = static_cast<uint8_t>(openedSize);
    m_lastOpenRequest = packet.header.sequence;
    m_lastOpenSize = static_cast<uint8_t>(encoded.Size());
    std::copy_n(encoded.Data(), encoded.Size(), m_lastOpen.begin());
    if (ordered && m_streamToken != 0U) (void)PublishProgress();
    return Result::Ok;
}

ConnectionSession::Result ConnectionSession::HandleOpened(
    const wire::PacketView& packet) {
    if (m_state != State::Active || packet.header.token != m_connectionToken ||
        (packet.header.sequence != 1U && packet.header.sequence != 2U)) {
        return Result::Unexpected;
    }
    const auto* const body = packet.body.Data();
    const uint32_t streamToken = fxc::ReadU32LE(body);
    const uint16_t maximumBody = fxc::ReadU16LE(body + 4U);
    const uint8_t capacity = body[6U];
    const uint8_t lane = body[7U];
    const uint16_t status = fxc::ReadU16LE(body + 8U);
    const bool state = packet.header.sequence == 1U;
    const uint8_t requestedCapacity = state ? STATE_CAPACITY
                                            : REVERSE_OBJECT_CAPACITY;
    const uint16_t requestedBody = state ? STATE_BODY_BYTES
                                         : m_packetMaximum - wire::HEADER_BYTES;
    if (status != 0U || streamToken == 0U ||
        (streamToken & 0x80000000U) == 0U || lane != 1U || capacity == 0U ||
        capacity > requestedCapacity || maximumBody == 0U ||
        maximumBody > requestedBody) {
        return Result::Conflict;
    }
    if (state) {
        const bool bound = m_states.Token() != 0U;
        if (m_states.Bind(streamToken, capacity, maximumBody)) return Result::Ok;
        return bound ? Result::Conflict : Result::NoCapacity;
    }
    if (m_replies.Token() != 0U) {
        return m_replies.Token() == streamToken &&
                m_replies.MaximumBody() == maximumBody &&
                m_replies.Capacity() == capacity
            ? Result::Ok : Result::Conflict;
    }
    return m_replies.Start(streamToken, capacity, maximumBody,
                           REVERSE_OBJECT_RECOVERY_MS, REVERSE_OBJECT_MAX_RECOVERY_MS)
        ? Result::Ok : Result::Conflict;
}

ConnectionSession::Result ConnectionSession::HandleReverseObjectProgress(
    const wire::PacketView& packet) {
    if (m_state != State::Active || m_replies.Token() == 0U ||
        packet.header.token != m_replies.Token()) {
        return Result::Unexpected;
    }
    const auto result = m_replies.ApplyProgress(
        packet.header.sequence, fxc::ReadU32LE(packet.body.Data()),
        fxc::ReadU32LE(packet.body.Data() + 4U),
        fxc::ReadU16LE(packet.body.Data() + 8U), fxc::Millis());
    // A delayed receipt can retire a refused retry. Release the scheduler too.
    if (m_selectedOutput == SelectedOutput::ReverseObject && !m_replies.HasSelected())
        m_selectedOutput = SelectedOutput::None;
    return SessionResult(result);
}

ConnectionSession::Result ConnectionSession::HandleQuery(
    const wire::PacketView& packet) {
    if (m_state != State::Active) {
        return Result::Unexpected;
    }
    if (packet.header.token == m_states.Token()) {
        const bool matched = m_states.Replay([&](uint8_t code) {
            return StateOutputAllowed(code) &&
                (packet.header.sequence == 0U || code == packet.header.sequence ||
                 (packet.header.sequence == owner_pairing_session_wire::STATUS_CODE &&
                  code >= owner_pairing_session_wire::STATUS_CODE &&
                  code <= owner_pairing_session_wire::IDENTITY_HIGH_CODE));
        });
        return matched ? Result::Ok : Result::Unexpected;
    }
    if (packet.header.token == m_objects.Token()) {
        if (packet.header.sequence == 0U) {
            return PublishObjectProgress() ? Result::Ok : Result::Unexpected;
        }
        return SessionResult(m_objects.RequestReceipt(packet.header.token,
                                                      packet.header.sequence));
    }
    if (packet.header.token == m_replies.Token()) {
        const auto result = m_replies.Query(packet.header.sequence, ReverseAccess());
        if (result == fxc::ObjectTransferResult::Ok) return Result::Ok;
        if (!m_productAccess) return Result::NotReady;
        return packet.header.sequence == 0U ? Result::Ok : Result::Unexpected;
    }
    if (packet.header.token != m_streamToken) return Result::Unexpected;
    if (packet.header.sequence == 0U) {
        // Checkpoint bytes retain the exact domain revision, digest and
        // exception bitmap until superseded. Re-arm the coalesced slot so a
        // lost notification can be recovered without re-running the domain.
        if (m_checkpoint.size != 0U) m_checkpoint.pending = true;
    } else {
        Window::Outcome outcome;
        if (m_orderedWindow.ReadOutcome(m_streamToken, packet.header.sequence,
                                        outcome) &&
            outcome.disposition != Window::Disposition::Applied) {
            (void)PublishOutcome(packet.header.sequence, outcome);
        }
    }
    (void)PublishProgress();
    return Result::Ok;
}

ConnectionSession::Result ConnectionSession::HandleConfirm(
    const wire::PacketView& packet) {
    if (m_state != State::Active || packet.header.token != m_streamToken) {
        return Result::Unexpected;
    }
    const auto result = m_orderedWindow.ConfirmThrough(
        m_streamToken, packet.header.sequence);
    if (result != Window::Result::Ok && result != Window::Result::Duplicate) {
        return Result::Unexpected;
    }
    (void)PublishProgress();
    return Result::Ok;
}

ConnectionSession::Result ConnectionSession::HandleClose(
    const wire::PacketView& packet) {
    if (m_state != State::Active) return Result::Unexpected;
    const uint32_t token = packet.header.token;
    const wire::PacketView closed{
        {wire::Kind::Control, uint8_t(wire::Control::Closed), token, 0U}, {}};
    if (token == m_lastClosedToken) {
        return QueueLifecycle(closed) ? Result::Ok : Result::NoCapacity;
    }
    const bool ordered = token == m_streamToken;
    const bool object = token == m_objects.Token();
    if (!ordered && !object) return Result::Unexpected;
    if (ordered) {
        Window::Progress progress;
        if (!m_orderedWindow.ReadProgress(token, progress)) return Result::Unexpected;
        if (progress.confirmedThrough != progress.terminalThrough ||
            progress.receivedBits != 0U) {
            (void)PublishProgress();
            return Result::NoCapacity;
        }
    } else if (m_objects.HasPending() || m_objectStreamBusy ||
               m_objects.HeldCredits() != 0U) {
        (void)PublishObjectProgress();
        return Result::NoCapacity;
    }
    // Failed notification admission must leave the original stream intact.
    if (!QueueLifecycle(closed)) return Result::NoCapacity;
    m_lastClosedToken = token;
    if (ordered) {
        (void)m_orderedWindow.Retire(token);
        m_streamToken = 0U;
        m_orderedMaximumBody = 0U;
        m_progress = {};
        m_checkpoint = {};
        m_outcome = {};
        if (m_selectedOutput == SelectedOutput::Progress ||
            m_selectedOutput == SelectedOutput::Checkpoint ||
            m_selectedOutput == SelectedOutput::Outcome) {
            m_selectedOutput = SelectedOutput::None;
        }
    } else {
        m_objects.Reset();
        m_objectProgress = {};
        if (m_selectedOutput == SelectedOutput::ObjectProgress) {
            m_selectedOutput = SelectedOutput::None;
        }
    }
    return Result::Ok;
}

bool ConnectionSession::QueueLifecycle(const wire::PacketView& packet) {
    for (uint8_t offset = 0U; offset < m_lifecycleCount; ++offset) {
        const auto& current =
            m_lifecycle[(m_lifecycleHead + offset) % 2U];
        std::array<uint8_t, INTERACTIVE_PACKET_BYTES> encoded{};
        size_t size = 0U;
        if (wire::Codec::Encode(packet, {encoded.data(), encoded.size()}, size) ==
                wire::Error::None &&
            current.size == size &&
            std::equal(encoded.begin(), encoded.begin() + size,
                       current.bytes.begin())) {
            return true;
        }
    }
    if (m_lifecycleCount >= 2U) return false;
    auto& output = m_lifecycle[(m_lifecycleHead + m_lifecycleCount) % 2U];
    if (!SetOutput(output, packet)) return false;
    ++m_lifecycleCount;
    return true;
}

bool ConnectionSession::QueueStateOpen() {
    if (m_state != State::Active || m_connectionToken == 0U ||
        m_states.Token() != 0U) {
        return false;
    }
    std::array<uint8_t, 8U> body{};
    fxc::WriteU16LE(LITCHCRAFT_STATE_TOPIC, body.data());
    body[2U] = 1U;
    body[3U] = STATE_CAPACITY;
    fxc::WriteU16LE(STATE_BODY_BYTES, body.data() + 4U);
    fxc::WriteU16LE(EXPECTED_FEEDBACK_MS, body.data() + 6U);
    const wire::PacketView open{{wire::Kind::Control,
                                 uint8_t(wire::Control::Open),
                                 m_connectionToken, 1U},
                                {body.data(), body.size()}};
    if (!QueueLifecycle(open)) return false;
    m_stateOpenSentAtMs = fxc::Millis();
    return true;
}

bool ConnectionSession::QueueReverseObjectOpen() {
    if (m_state != State::Active || m_connectionToken == 0U ||
        m_replies.Token() != 0U) {
        return false;
    }
    std::array<uint8_t, 8U> body{};
    fxc::WriteU16LE(LITCHCRAFT_REVERSE_OBJECT_TOPIC, body.data());
    body[2U] = 1U;
    body[3U] = REVERSE_OBJECT_CAPACITY;
    fxc::WriteU16LE(
        static_cast<uint16_t>(m_packetMaximum - wire::HEADER_BYTES),
        body.data() + 4U);
    fxc::WriteU16LE(EXPECTED_FEEDBACK_MS, body.data() + 6U);
    const wire::PacketView open{{wire::Kind::Control,
                                 uint8_t(wire::Control::Open),
                                 m_connectionToken, 2U},
                                {body.data(), body.size()}};
    if (!QueueLifecycle(open)) return false;
    m_reverseObjectOpenSentAtMs = fxc::Millis();
    return true;
}

bool ConnectionSession::SelectStateOutputWithinBurst() {
    return m_states.Select(
        [this](uint8_t code) { return StateOutputAllowed(code); },
        [](uint8_t code) {
            return code == LITCHCRAFT_STATE_CODE ||
                code == settings_state_wire::LIVE_PALETTE_STATE_CODE ||
                code == RUNTIME_HEALTH_STATE_CODE ||
                (code >= home_state_wire::FIRST_STATE_CODE &&
                 code <= home_state_wire::LAST_STATE_CODE) ||
                code == LITCHCRAFT_STORE_EDIT_STATE_CODE ||
                code == LITCHCRAFT_STORE_AUTHORITY_STATE_CODE ||
                (code >= BUTTON_STATE_FIRST_CODE && code <= BUTTON_STATE_LAST_CODE);
        });
}

bool ConnectionSession::SelectNextReverseObjectOutput() {
    return m_replies.Select(ReverseAccess());
}

bool ConnectionSession::SetOutput(Output& output,
                                  const wire::PacketView& packet) {
    size_t size = 0U;
    if (wire::Codec::Encode(packet, {output.bytes.data(), output.bytes.size()},
                            size) != wire::Error::None ||
        size > UINT8_MAX) {
        return false;
    }
    output.size = static_cast<uint8_t>(size);
    output.pending = true;
    return true;
}

bool ConnectionSession::PublishProgress() {
    Window::Progress progress;
    if (!m_orderedWindow.ReadProgress(m_streamToken, progress)) return false;
    std::array<uint8_t, 10U> body{};
    fxc::WriteU32LE(progress.confirmedThrough, body.data());
    fxc::WriteU32LE(progress.grantThrough, body.data() + 4U);
    const uint32_t shift = progress.terminalThrough - progress.confirmedThrough;
    const uint16_t receivedAhead = static_cast<uint16_t>(
        shift >= 64U ? 0U : (progress.receivedBits >> shift));
    fxc::WriteU16LE(receivedAhead, body.data() + 8U);
    return SetOutput(m_progress,
                     {{wire::Kind::Control,
                       uint8_t(wire::Control::Progress), m_streamToken,
                       progress.terminalThrough},
                      {body.data(), body.size()}});
}

bool ConnectionSession::PublishObjectProgress() {
    if (m_objects.Token() == 0U || m_objects.Capacity() == 0U) return false;
    std::array<uint8_t, 10U> body{};
    fxc::WriteU32LE(m_objects.AcceptedThrough(), body.data());
    fxc::WriteU32LE(m_objects.GrantThrough(), body.data() + 4U);
    fxc::WriteU16LE(0U, body.data() + 8U);
    return SetOutput(m_objectProgress,
                     {{wire::Kind::Control,
                       uint8_t(wire::Control::Progress), m_objects.Token(),
                       m_objects.AcceptedThrough()},
                      {body.data(), body.size()}});
}

bool ConnectionSession::PublishCheckpoint(const uint32_t domainRevision,
                                          const uint32_t domainDigest) {
    Window::Progress progress;
    if (!m_orderedWindow.ReadProgress(m_streamToken, progress)) return false;
    uint16_t exceptions = 0U;
    for (uint8_t bit = 0U; bit < ORDERED_CAPACITY &&
                           progress.terminalThrough > bit;
         ++bit) {
        Window::Outcome outcome;
        const uint32_t sequence = progress.terminalThrough - bit;
        if (m_orderedWindow.ReadOutcome(m_streamToken, sequence, outcome) &&
            outcome.disposition != Window::Disposition::Applied) {
            exceptions |= static_cast<uint16_t>(1U << bit);
        }
    }
    std::array<uint8_t, 10U> body{};
    fxc::WriteU32LE(m_productAccess ? domainRevision : 0U, body.data());
    fxc::WriteU32LE(m_productAccess ? domainDigest : 0U, body.data() + 4U);
    fxc::WriteU16LE(exceptions, body.data() + 8U);
    return SetOutput(m_checkpoint,
                     {{wire::Kind::Control,
                       uint8_t(wire::Control::Checkpoint), m_streamToken,
                       progress.terminalThrough},
                      {body.data(), body.size()}});
}

bool ConnectionSession::PublishOutcome(const uint32_t sequence,
                                       const Window::Outcome& outcome) {
    std::array<uint8_t, 3U> body{};
    body[0U] = static_cast<uint8_t>(outcome.disposition);
    fxc::WriteU16LE(outcome.reason, body.data() + 1U);
    return SetOutput(m_outcome,
                     {{wire::Kind::Control,
                       uint8_t(wire::Control::Outcome), m_streamToken,
                       sequence},
                      {body.data(), body.size()}});
}

bool ConnectionSession::CopyOutput(const Output& output, uint8_t* const out,
                                   const size_t capacity,
                                   size_t& outSize) const {
    if (!output.pending || capacity < output.size) return false;
    std::copy_n(output.bytes.begin(), output.size, out);
    outSize = output.size;
    return true;
}

bool ConnectionSession::CopyReverseObject(uint8_t* const out,
                                          const size_t capacity,
                                          size_t& outSize) const {
    return m_replies.Copy(out, capacity, outSize, ReverseAccess());
}

} // namespace modules
