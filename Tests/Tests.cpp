// Runs the module's own voice code with an imitated engine and a clock that the tests move.
// Utility/EngineUTIL.cpp, the bridge to the engine, is the only file of the module that is replaced.
#define NOMINMAX
#include "../Main.h"
#include "../API.h"
#include <extdll.h>
#include <meta_api.h>
#include <GoldSrcEngineStructs.h>
#include <EngineUTIL.h>
#include <CRC32.h>
#include <SteamID.h>
#include <opus.h>
#include "../VoiceCodecs/SILK/SKP_Silk_SigProc_FIX.h"
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>

typedef std::vector<uint8_t> Packet;

extern bool g_fThreadModeEnabled;
extern cvar_t *g_pcvarVoiceEnable, *g_pcvarVoiceQuality, *g_pcvarMaxDelta, *g_pcvarDefaultCodec, *g_pcvarHltvCodec;

// ==================== the imitated engine ====================

const size_t TALKER = 1, STEAM_LISTENER = 2, OLD_LISTENER = 3, SECOND_TALKER = 4;

// Where PlaySound looks for its files
const char GAME_FOLDER[] = "/tmp";

static client_t g_clients[MAX_CLIENTS];
static edict_t g_edicts[MAX_CLIENTS + 1];
static Packet g_message;
static size_t g_messagePosition;
static bool g_isBadRead;
static int g_droppedCount;
static int g_logLineCount;
static std::string g_lastLogLine;
static std::string g_console;
static std::vector<const char *> g_command;

void EngineUTIL::Init(Module &engineModule) {}
bool EngineUTIL::IsReHLDS() { return true; }
size_t EngineUTIL::GetClientIndex(const client_t *client) { return client - g_clients + 1; }
client_t *EngineUTIL::GetClientByIndex(size_t clientIndex) { return &g_clients[clientIndex - 1]; }
void EngineUTIL::DropClient(client_t *client, bool breakConnection, const char *reasonFormat, ...) { g_droppedCount++; }

static bool ReadMessage(void *data, size_t size) {
	if (g_messagePosition + size > g_message.size()) {
		g_isBadRead = true;
		return false;
	}
	memcpy(data, &g_message[g_messagePosition], size);
	g_messagePosition += size;
	return true;
}

uint16_t EngineUTIL::MSG_ReadUInt16() {
	uint16_t value;
	return ReadMessage(&value, sizeof(value)) ? value : 0xFFFF;
}

bool EngineUTIL::MSG_ReadBuf(void *data, size_t size) { return ReadMessage(data, size); }

static void Write(sizebuf_t *message, const void *data, size_t size) {
	memcpy(message->data + message->cursize, data, size);
	message->cursize += size;
}

void EngineUTIL::MSG_WriteUInt8_UnSafe(sizebuf_t *message, uintmax_t value) { Write(message, &value, sizeof(uint8_t)); }
void EngineUTIL::MSG_WriteUInt16_UnSafe(sizebuf_t *message, uintmax_t value) { Write(message, &value, sizeof(uint16_t)); }
void EngineUTIL::MSG_WriteBuf_UnSafe(sizebuf_t *message, void *data, size_t size) { Write(message, data, size); }
size_t EngineUTIL::MSG_GetRemainBytesCount(sizebuf_t *message) { return message->maxsize - message->cursize; }

IRehldsApi *EngineUTIL::GetRehldsAPI() { return nullptr; }

static void LogMessage(plid_t plugin, const char *format, ...) {
	char line[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	g_lastLogLine = line;
	g_logLineCount++;
}

static void StartEngine() {
	static globalvars_t globals;
	static meta_globals_t metaGlobals;
	static mutil_funcs_t metaUtilFuncs;
	static int originalResult;
	static cvar_t voiceEnable = {"sv_voiceenable", "1", 0, 1.0f};
	static cvar_t voiceQuality = {"sv_voicequality", "5", 0, 5.0f};
	static cvar_t maxDelta = {"VTC_MaxDelta", "200", 0, 200.0f};
	static cvar_t volume = {"VTC_Volume", "1.0", 0, 1.0f};
	static cvar_t forceSendHltv = {"VTC_ForceSendHLTV", "1", 0, 1.0f};
	static cvar_t oldCodec = {"VTC_DefaultCodec", "old", 0, 0.0f};

	globals.maxClients = MAX_CLIENTS;
	gpGlobals = &globals;
	metaGlobals.orig_ret = &originalResult;
	gpMetaGlobals = &metaGlobals;

	metaUtilFuncs.pfnLogMessage = &LogMessage;
	metaUtilFuncs.pfnGetGameInfo = [](plid_t plugin, ginfo_t tag) { return GAME_FOLDER; };
	gpMetaUtilFuncs = &metaUtilFuncs;

	g_engfuncs.pfnCmd_Argv = [](int index) { return size_t(index) < g_command.size() ? g_command[index] : ""; };
	g_engfuncs.pfnIndexOfEdict = [](const edict_t *entity) { return int(entity - g_edicts); };
	g_engfuncs.pfnSzFromIndex = [](int offset) { return "player"; };
	g_engfuncs.pfnGetPlayerAuthId = [](edict_t *client) { return "STEAM_0:0:1"; };
	g_engfuncs.pfnServerPrint = [](const char *text) { g_console += text; };

	g_pcvarVoiceEnable = &voiceEnable;
	g_pcvarVoiceQuality = &voiceQuality;
	g_pcvarMaxDelta = &maxDelta;
	g_pcvarVolumeOldToNew = g_pcvarVolumeNewToOld = &volume;
	g_pcvarForceSendHLTV = &forceSendHltv;
	g_pcvarDefaultCodec = g_pcvarHltvCodec = &oldCodec;

	VTC_InitCodecs();
}

// ==================== players ====================

static void Command(size_t clientIndex, const char *command) {
	g_command = {command};
	OnClientCommandReceiving(&g_edicts[clientIndex]);
}

static void Join(size_t clientIndex, bool isSteam) {
	client_t &client = g_clients[clientIndex - 1];
	client.m_fActive = client.m_fSpawned = client.m_fZombie = client.m_fConnected = true;
	client.m_Datagram.data = (byte *)client.m_szDatagramBuffer;
	client.m_Datagram.maxsize = sizeof(client.m_szDatagramBuffer);
	client.m_bsVoiceStreams[0] = 0xFFFFFFFF;
	client.m_iUserID = 100 + clientIndex;
	snprintf(client.m_szPlayerName, sizeof(client.m_szPlayerName), "player %u", unsigned(clientIndex));

	char rejectReason[128];
	OnClientConnected(&g_edicts[clientIndex], client.m_szPlayerName, "", rejectReason);

	// A client with Steam voice does not know vgui_runscript and hands it back to the server
	Command(clientIndex, "VTC_CheckStart");
	if (isSteam) {
		Command(clientIndex, "vgui_runscript");
	}
	Command(clientIndex, "VTC_CheckEnd");
}

static void StartMap(bool isTalkerSteam) {
	for (auto &client : g_clients) {
		client.m_fZombie = false;
	}
	Join(TALKER, isTalkerSteam);
	Join(STEAM_LISTENER, true);
	Join(OLD_LISTENER, false);
	Join(SECOND_TALKER, false);
	g_droppedCount = 0;
	g_logLineCount = 0;
	TestClock::Time() += 10s;
}

static void SendMessage(size_t clientIndex, const Packet &message) {
	g_message = message;
	g_messagePosition = 0;
	g_isBadRead = false;
	for (auto &client : g_clients) {
		client.m_Datagram.cursize = 0;
	}
	SV_ParseVoiceData_Hook(&g_clients[clientIndex - 1]);
}

static void Send(size_t clientIndex, const Packet &packet) {
	uint16_t size = uint16_t(packet.size());
	Packet message((uint8_t *)&size, (uint8_t *)&size + sizeof(size));
	message.insert(message.end(), packet.begin(), packet.end());
	SendMessage(clientIndex, message);
}

// The voice that one client got from the last packet
static Packet Heard(size_t clientIndex) {
	const sizebuf_t &datagram = g_clients[clientIndex - 1].m_Datagram;
	if (datagram.cursize < 4 || datagram.data[0] != SVC_VOICEDATA) {
		return {};
	}
	return Packet(datagram.data + 4, datagram.data + datagram.cursize);
}

// ==================== talkers ====================

// Syllables with a gliding pitch: enough like a voice for the codecs
static std::vector<int16_t> Speech(size_t sampleRate, double seconds, double loudness) {
	std::vector<int16_t> samples(size_t(sampleRate * seconds));
	double phase = 0;
	for (size_t i = 0; i < samples.size(); i++) {
		double time = double(i) / sampleRate;
		double pitch = 130 + 30 * sin(time * 2.1);
		phase += 2 * M_PI * pitch / sampleRate;
		double sound = 0;
		for (int harmonic = 1; harmonic <= 20; harmonic++) {
			sound += sin(phase * harmonic) / (1 + fabs(harmonic * pitch - 600) / 300);
		}
		double syllable = 0.55 + 0.45 * sin(time * 2 * M_PI * 3.5);
		samples[i] = int16_t(std::max(-32768.0, std::min(32767.0, sound * syllable * loudness)));
	}
	return samples;
}

// Steam's voice packet: SteamID, commands, checksum
class SteamPacket {
	Packet _bytes;

	void Append(const void *data, size_t size) {
		_bytes.insert(_bytes.end(), (const uint8_t *)data, (const uint8_t *)data + size);
	}
public:
	SteamPacket(uint64_t steamId = 0x0110000100000010) {
		Append(&steamId, sizeof(steamId));
	}
	SteamPacket &Command(uint8_t command, uint16_t argument) {
		Append(&command, sizeof(command));
		Append(&argument, sizeof(argument));
		return *this;
	}
	SteamPacket &Voice(uint8_t command, const Packet &payload) {
		Command(command, uint16_t(payload.size()));
		Append(payload.data(), payload.size());
		return *this;
	}
	SteamPacket &Byte(uint8_t value) {
		Append(&value, sizeof(value));
		return *this;
	}
	Packet Close() {
		CRC32 checksum;
		checksum.Init();
		checksum.Update(_bytes.data(), _bytes.size());
		checksum.Final();
		uint32_t value = checksum.ToUInt32();
		Append(&value, sizeof(value));
		return _bytes;
	}
};

class SteamTalker {
	static const size_t FRAME = 480;

	OpusEncoder *_encoder;
	std::vector<int16_t> _speech = Speech(24000, 10, 6000);
	size_t _position = 0;
	uint16_t _sequence = 0;
public:
	SteamTalker() {
		int error;
		_encoder = opus_encoder_create(24000, 1, OPUS_APPLICATION_VOIP, &error);
	}
	~SteamTalker() {
		opus_encoder_destroy(_encoder);
	}
	Packet Payload(size_t frames = 3) {
		Packet payload;
		for (size_t i = 0; i < frames; i++) {
			uint8_t encoded[1024];
			uint16_t header[2];
			header[0] = uint16_t(opus_encode(_encoder, &_speech[_position], FRAME, encoded, sizeof(encoded)));
			header[1] = _sequence++;
			payload.insert(payload.end(), (uint8_t *)header, (uint8_t *)header + sizeof(header));
			payload.insert(payload.end(), encoded, encoded + header[0]);
			_position = (_position + FRAME) % (_speech.size() - FRAME);
		}
		return payload;
	}
	Packet Next() {
		return SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, Payload()).Close();
	}
	// The pause is told in samples, in front of the speech that follows it
	Packet NextAfterPause(int milliseconds) {
		return SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Command(VPC_VDATA_SILENCE, uint16_t(milliseconds * 24))
			.Voice(VPC_VDATA_OPUS_PLC, Payload()).Close();
	}
};

class OldTalker {
	VoiceCodec_Speex _codec{5};
	std::vector<int16_t> _speech = Speech(8000, 10, 6000);
	size_t _position = 0;
public:
	Packet Next() {
		Packet packet(1024);
		packet.resize(_codec.Encode(&_speech[_position], 480, packet.data(), packet.size()));
		_position = (_position + 480) % (_speech.size() - 480);
		return packet;
	}
};

const auto PACKET_LENGTH = 60ms;
const size_t SPEEX_FRAME = 38;

// ==================== tests ====================

static int g_failedCount;

static void Check(bool isRight, const std::string &what) {
	printf("%s  %s\n", isRight ? "ok    " : "FAILED", what.c_str());
	g_failedCount += !isRight;
}

static void TestVoiceBetweenBothKinds() {
	StartMap(true);
	SteamTalker steam;
	bool isUntouched = true, isSpeex = true;
	for (int i = 0; i < 50; i++, TestClock::Time() += PACKET_LENGTH) {
		Packet packet = steam.Next();
		Send(TALKER, packet);
		isUntouched &= Heard(STEAM_LISTENER) == packet;
		isSpeex &= Heard(OLD_LISTENER).size() == 3 * SPEEX_FRAME;
	}
	Check(isUntouched, "a Steam listener gets the packet of a Steam talker byte for byte");
	Check(isSpeex, "an old listener gets the same speech as Speex");

	StartMap(false);
	OldTalker old;
	isUntouched = true;
	bool isSteam = true;
	for (int i = 0; i < 50; i++, TestClock::Time() += PACKET_LENGTH) {
		Packet packet = old.Next();
		Send(TALKER, packet);
		isUntouched &= Heard(OLD_LISTENER) == packet;
		isSteam &= Heard(STEAM_LISTENER).size() > 18 && Heard(STEAM_LISTENER)[11] == VPC_VDATA_SILK;
	}
	Check(isUntouched, "an old listener gets the packet of an old talker byte for byte");
	Check(isSteam, "a Steam listener gets the same speech as a Steam packet");
}

static void TestLimit() {
	StartMap(true);
	SteamTalker steam;
	int heard = 0;
	for (int i = 0; i < 500; i++) {
		Send(TALKER, steam.Next());
		heard += !Heard(STEAM_LISTENER).empty();
	}
	Check(heard == 4, "30 seconds of speech sent at once: only the first 4 packets pass, got " + std::to_string(heard));
}

static void TestPause() {
	// What Steam sends after a pause: the length of the pause, then the speech that goes on
	for (int pause : {200, 250, 400, 700, 1000, 2000}) {
		StartMap(true);
		SteamTalker steam;
		Send(TALKER, steam.Next());
		TestClock::Time() += PACKET_LENGTH + milliseconds(pause);

		int steamHeard = 0, oldHeard = 0;
		for (int i = 0; i < 50; i++, TestClock::Time() += PACKET_LENGTH) {
			Send(TALKER, i == 0 ? steam.NextAfterPause(pause) : steam.Next());
			steamHeard += !Heard(STEAM_LISTENER).empty();
			oldHeard += !Heard(OLD_LISTENER).empty();
		}
		Check(steamHeard == 50 && oldHeard == 50, "after a pause of " + std::to_string(pause) + " ms all 50 packets pass, Steam got "
			+ std::to_string(steamHeard) + ", old got " + std::to_string(oldHeard));
	}

	StartMap(true);
	SteamTalker steam;
	SteamPacket longPause;
	longPause.Command(VPC_SETSAMPLERATE, 24000);
	for (int i = 0; i < 30; i++) {
		longPause.Command(VPC_VDATA_SILENCE, 0xFFFF);
	}
	Send(TALKER, longPause.Voice(VPC_VDATA_OPUS_PLC, steam.Payload()).Close());
	Check(!Heard(STEAM_LISTENER).empty() && !Heard(OLD_LISTENER).empty() && g_droppedCount == 0, "a pause of 80 seconds is no reason to drop anybody");

	StartMap(true);
	bool isQuiet = true;
	for (int i = 0; i < 100; i++) {
		Send(TALKER, SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Command(VPC_VDATA_SILENCE, 480).Close());
		isQuiet &= Heard(STEAM_LISTENER).empty() && Heard(OLD_LISTENER).empty();
	}
	Check(isQuiet && !g_voiceTranscoderAPI.IsClientSpeaking(TALKER), "packets with nothing but a pause go to nobody and are not speaking");
	Packet end = SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, {0xFF, 0xFF}).Close();
	Send(TALKER, end);
	Check(Heard(STEAM_LISTENER) == end && g_clients[OLD_LISTENER - 1].m_Datagram.cursize == 0 && !g_voiceTranscoderAPI.IsClientSpeaking(TALKER),
		"the mark for the end of a speech alone: Steam gets it, old gets nothing, it is not speaking");
	Send(TALKER, steam.Next());
	Check(!Heard(STEAM_LISTENER).empty() && g_voiceTranscoderAPI.IsClientSpeaking(TALKER), "the speech after them passes");
}

static void TestUnreadablePackets() {
	SteamTalker steam;
	Packet wrongChecksum = steam.Next();
	wrongChecksum.back() ^= 1;
	Packet longSilk(2 + 1025);
	longSilk[0] = 1025 & 0xFF;
	longSilk[1] = 1025 >> 8;
	const std::vector<std::pair<const char *, Packet>> packets = {
		{"voice in a format of a newer Steam", SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(5, steam.Payload()).Close()},
		{"48000 Hz", SteamPacket().Command(VPC_SETSAMPLERATE, 48000).Voice(VPC_VDATA_OPUS_PLC, steam.Payload()).Close()},
		{"11025 Hz", SteamPacket().Command(VPC_SETSAMPLERATE, 11025).Voice(VPC_VDATA_OPUS_PLC, steam.Payload()).Close()},
		{"invalid Opus data", SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, {2, 0, 0, 0, 0x03, 0x00}).Close()},
		{"an Opus frame longer than the data", SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, {200, 0, 0, 0, 1, 2}).Close()},
		{"a SILK frame longer than SILK allows", SteamPacket().Command(VPC_SETSAMPLERATE, 16000).Voice(VPC_VDATA_SILK, longSilk).Close()},
		{"voice data shorter than its size", SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Command(VPC_VDATA_OPUS_PLC, 500).Byte(1).Close()},
		{"bytes left at the end", SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, steam.Payload()).Byte(0).Byte(0).Close()},
		{"wrong checksum", wrongChecksum},
		{"invalid SteamID", SteamPacket(0).Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, steam.Payload()).Close()},
		{"too small", Packet(10)}
	};
	for (const auto &packet : packets) {
		StartMap(true);
		bool isHeard = false;
		for (int i = 0; i < 5; i++, TestClock::Time() += PACKET_LENGTH) {
			Send(TALKER, packet.second);
			isHeard |= !Heard(STEAM_LISTENER).empty() || !Heard(OLD_LISTENER).empty();
		}
		int logLineCount = g_logLineCount;
		Send(TALKER, steam.Next());
		bool isNextHeard = !Heard(STEAM_LISTENER).empty() && !Heard(OLD_LISTENER).empty();
		Check(g_droppedCount == 0 && !isHeard && isNextHeard && logLineCount == 1, std::string(packet.first) + ": nobody gets it, nobody is dropped, one line in the log, the next packet passes ("
			+ (isHeard ? "heard, " : "") + std::to_string(g_droppedCount) + " dropped, " + std::to_string(logLineCount) + " lines: " + g_lastLogLine + ")");
	}

	StartMap(false);
	OldTalker old;
	Send(TALKER, Packet(40, 0x55));
	bool isHeard = !Heard(OLD_LISTENER).empty() || !Heard(STEAM_LISTENER).empty();
	TestClock::Time() += PACKET_LENGTH;
	Send(TALKER, old.Next());
	Check(!isHeard && !Heard(OLD_LISTENER).empty() && !Heard(STEAM_LISTENER).empty(), "40 unreadable bytes of an old client: nobody gets them, the next packet passes");

	StartMap(false);
	Send(TALKER, Packet(SPEEX_FRAME, 0xFF));
	Check(Heard(OLD_LISTENER).empty() && Heard(STEAM_LISTENER).empty() && g_droppedCount == 0, "a frame that Speex cannot read: nobody gets it");

	StartMap(false);
	Packet message = {76, 0};
	message.resize(2 + 38);
	SendMessage(TALKER, message);
	Check(g_isBadRead && Heard(OLD_LISTENER).empty() && Heard(STEAM_LISTENER).empty(), "a message shorter than it says: nobody gets anything");

	StartMap(false);
	for (int i = 0; i < 100; i++) {
		Send(TALKER, {});
	}
	bool isEmptyHeard = !Heard(OLD_LISTENER).empty() || g_clients[OLD_LISTENER - 1].m_Datagram.cursize != 0;
	Send(TALKER, old.Next());
	Check(!isEmptyHeard && !Heard(OLD_LISTENER).empty() && g_logLineCount == 0, "empty packets are ignored");
}

// Speech as SILK, with one or more frames of 20 ms in a payload
class SilkTalker {
	std::vector<uint8_t> _encoder;
	SKP_SILK_SDK_EncControlStruct _settings;
	std::vector<int16_t> _speech;
	size_t _position = 0;
public:
	SilkTalker(int sampleRate, int frames) : _speech(Speech(sampleRate, 3, 6000)) {
		int encoderSize;
		SKP_Silk_SDK_Get_Encoder_Size(&encoderSize);
		_encoder.resize(encoderSize);
		SKP_Silk_SDK_InitEncoder(_encoder.data(), &_settings);
		_settings.API_sampleRate = sampleRate;
		_settings.maxInternalSampleRate = sampleRate;
		_settings.packetSize = sampleRate / 50 * frames;
		_settings.bitRate = 25000;
		_settings.packetLossPercentage = 0;
		_settings.complexity = 2;
		_settings.useInBandFEC = 0;
		_settings.useDTX = 0;
	}
	Packet Payload() {
		uint8_t encoded[1024];
		int16_t encodedSize = sizeof(encoded);
		SKP_Silk_SDK_Encode(_encoder.data(), &_settings, &_speech[_position], _settings.packetSize, encoded, &encodedSize);
		_position = (_position + _settings.packetSize) % (_speech.size() - _settings.packetSize);
		Packet payload((uint8_t *)&encodedSize, (uint8_t *)&encodedSize + sizeof(encodedSize));
		payload.insert(payload.end(), encoded, encoded + encodedSize);
		return payload;
	}
};

static void TestSilkWithThreeFrames() {
	StartMap(true);
	SilkTalker silk(16000, 3);
	bool isUntouched = true, isWhole = true;
	for (int i = 0; i < 50; i++, TestClock::Time() += PACKET_LENGTH) {
		Packet packet = SteamPacket().Command(VPC_SETSAMPLERATE, 16000).Voice(VPC_VDATA_SILK, silk.Payload()).Close();
		Send(TALKER, packet);
		isUntouched &= Heard(STEAM_LISTENER) == packet;
		isWhole &= Heard(OLD_LISTENER).size() == 3 * SPEEX_FRAME;
	}
	Check(isUntouched && isWhole, "SILK with three frames in one payload: Steam gets it untouched, old gets all three");
}

static void TestLimitOfPacketsWithoutSound() {
	// Two seconds of speech and then something unknown: the server has decoded the speech before it sees that
	SteamTalker steam;
	const std::vector<std::pair<const char *, Packet>> packets = {
		{"speech with an unknown command after it", SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, steam.Payload(20)).Command(5, 0).Close()},
		{"an unknown command alone", SteamPacket().Command(5, 0).Close()},
		{"the mark for the end of a speech alone", SteamPacket().Command(VPC_SETSAMPLERATE, 24000).Voice(VPC_VDATA_OPUS_PLC, {0xFF, 0xFF}).Close()}
	};
	for (const auto &packet : packets) {
		StartMap(true);
		for (int i = 0; i < 100; i++) {
			Send(TALKER, packet.second);
		}
		Send(TALKER, steam.Next());
		bool isHeardAtOnce = !Heard(STEAM_LISTENER).empty();
		TestClock::Time() += 500ms;
		Send(TALKER, steam.Next());
		Check(!isHeardAtOnce && !Heard(STEAM_LISTENER).empty(), std::string("100 times ") + packet.first + ": it counts as time for the limit, the talker is heard again half a second later");
	}
}

static void TestLoudOldVoice() {
	void *decoder = speex_decoder_init(&speex_nb_mode);
	int enhancement = 1;
	speex_decoder_ctl(decoder, SPEEX_SET_ENH, &enhancement);
	SpeexBits bits;
	speex_bits_init(&bits);

	VoiceCodec_Speex codec(5);
	std::vector<int16_t> speech = Speech(8000, 5, 40000);
	int loudSampleCount = 0, wrongSampleCount = 0;
	for (size_t position = 0; position + 160 <= speech.size(); position += 160) {
		uint8_t encoded[SPEEX_FRAME];
		codec.Encode(&speech[position], 160, encoded, sizeof(encoded));

		int16_t decoded[2 * 160];
		size_t decodedCount = 0;
		codec.Decode(encoded, sizeof(encoded), decoded, sizeof(decoded) / sizeof(decoded[0]), decodedCount);

		float expected[160];
		speex_bits_read_from(&bits, (char *)encoded, sizeof(encoded));
		speex_decode(decoder, &bits, expected);
		for (size_t i = 0; i < decodedCount; i++) {
			float limited = std::max(-32768.0f, std::min(32767.0f, expected[i]));
			loudSampleCount += limited != expected[i];
			wrongSampleCount += fabs(limited - decoded[i]) > 1;
		}
	}
	speex_bits_destroy(&bits);
	speex_decoder_destroy(decoder);
	Check(loudSampleCount > 100 && wrongSampleCount == 0, "a loud old microphone: " + std::to_string(loudSampleCount) + " samples are too loud for 16 bits, "
		+ std::to_string(wrongSampleCount) + " come out wrong");
}

static uint64_t GetSteamId(const Packet &packet) {
	uint64_t steamId = 0;
	if (packet.size() >= sizeof(steamId)) {
		memcpy(&steamId, packet.data(), sizeof(steamId));
	}
	return steamId;
}

static void TestTwoOldTalkers() {
	StartMap(false);
	OldTalker first, second;
	Send(TALKER, first.Next());
	uint64_t firstId = GetSteamId(Heard(STEAM_LISTENER));
	Send(SECOND_TALKER, second.Next());
	uint64_t secondId = GetSteamId(Heard(STEAM_LISTENER));
	Check(SteamID(firstId).IsValid() && SteamID(secondId).IsValid() && firstId != secondId, "two old talkers have two SteamIDs for a Steam listener");

	Send(TALKER, first.Next());
	Check(GetSteamId(Heard(STEAM_LISTENER)) == firstId, "and each keeps his own");
}

static void TestCodecAnnouncement() {
	byte data[64];
	sizebuf_t message = {};
	message.data = data;
	message.maxsize = sizeof(data);
	SV_WriteVoiceCodec_Hook(nullptr, &message);

	const char expected[] = "\x34" "voice_speex\0\x05";
	Check(message.cursize == sizeof(expected) - 1 && memcmp(data, expected, message.cursize) == 0, "a client that spawns is told voice_speex and the quality 5");
}

static void TestStatus() {
	StartMap(true);
	SteamTalker steam;
	for (int i = 0; i < 10; i++) {
		Send(TALKER, steam.Next());
	}
	TestClock::Time() += 1s;
	Send(TALKER, SteamPacket().Command(5, 0).Close());
	OldTalker old;
	Send(SECOND_TALKER, old.Next());
	g_voiceTranscoderAPI.MuteClient(SECOND_TALKER);
	Send(SECOND_TALKER, old.Next());
	g_clients[OLD_LISTENER - 1].m_fFakeClient = true;

	g_console.clear();
	VTC_Status();
	g_clients[OLD_LISTENER - 1].m_fFakeClient = false;
	const char expected[] =
		"slot  userid  client  voice   heard  skipped  limited  name\n"
		"   1     101  steam   opus        4        1        6  player 1 [skipped: unknown command 5]\n"
		"   2     102  steam   -           0        0        0  player 2\n"
		"   4     104  old     speex       1        0        0  player 4 [muted]\n";
	Check(g_console == expected, "VTC_Status:\n" + g_console);
}

static void TestSilkRoom() {
	const int16_t UNTOUCHED = 0x5555;
	std::vector<int16_t> samples(160 + 480, UNTOUCHED);
	VoiceCodec_SILK codec(5);
	for (int sampleRate : {8000, 24000}) {
		Packet payload = SilkTalker(sampleRate, 1).Payload();
		size_t sampleCount = 0;
		bool isDecoded = codec.Decode(payload.data(), payload.size(), samples.data(), 160, sampleCount);
		bool isUntouched = std::all_of(samples.begin() + 160, samples.end(), [=](int16_t sample) { return sample == UNTOUCHED; });
		Check(isDecoded && sampleCount == 160 && isUntouched, "SILK of " + std::to_string(sampleRate) + " Hz in a buffer of 160 samples: nothing is written past it");
	}

	Packet threeFrames = SilkTalker(16000, 3).Payload(), next = SilkTalker(16000, 1).Payload();
	size_t sampleCount = 0;
	bool isDecoded = codec.Decode(threeFrames.data(), threeFrames.size(), samples.data(), 320, sampleCount);
	std::vector<int16_t> afterIt(160), alone(160);
	size_t afterItCount = 0, aloneCount = 0;
	codec.Decode(next.data(), next.size(), afterIt.data(), afterIt.size(), afterItCount);
	VoiceCodec_SILK(5).Decode(next.data(), next.size(), alone.data(), alone.size(), aloneCount);
	Check(!isDecoded && afterIt == alone, "SILK with three frames and room for two is refused, and the next payload sounds as if it had not been there");
}

// The value in VoiceTranscoder.cfg, which runs at the start of every map
static float g_voiceQualityInConfig;

static uint8_t GetAnnouncedQuality() {
	byte data[64];
	sizebuf_t message = {};
	message.data = data;
	message.maxsize = sizeof(data);
	SV_WriteVoiceCodec_Hook(nullptr, &message);
	return data[message.cursize - 1];
}

static bool IsOldVoiceHeard(size_t quality) {
	VoiceCodec_Speex codec(quality);
	Packet packet(1024);
	packet.resize(codec.Encode(Speech(8000, 1, 6000).data(), 480, packet.data(), packet.size()));
	Send(TALKER, packet);
	return Heard(OLD_LISTENER) == packet && !Heard(STEAM_LISTENER).empty();
}

static void TestVoiceQuality() {
	g_engfuncs.pfnCVarSetFloat = [](const char *name, float value) { g_pcvarVoiceQuality->value = value; };
	g_engfuncs.pfnServerCommand = [](char *command) {};
	g_engfuncs.pfnServerExecute = []() { g_pcvarVoiceQuality->value = g_voiceQualityInConfig; };
	g_engfuncs.pfnMessageBegin = [](int destination, int type, const float *origin, edict_t *receiver) {};
	g_engfuncs.pfnWriteString = [](const char *text) {};
	g_engfuncs.pfnMessageEnd = []() {};

	StartMap(false);
	g_pcvarVoiceQuality->value = 3;
	OnFrameStarted();
	Check(g_pcvarVoiceQuality->value == 5 && GetAnnouncedQuality() == 5 && IsOldVoiceHeard(5),
		"sv_voicequality 3 typed during a map: it goes back to the 5 that everybody was told");

	const std::vector<std::pair<float, size_t>> qualities = {{3, 3}, {1, 1}, {0, 1}, {-7, 1}, {6, 5}, {9, 5}, {1000, 5}, {5, 5}};
	for (const auto &quality : qualities) {
		g_voiceQualityInConfig = quality.first;
		OnServerActivated(g_edicts, MAX_CLIENTS + 1, MAX_CLIENTS);
		OnFrameStarted();
		StartMap(false);
		Check(g_pcvarVoiceQuality->value == quality.second && GetAnnouncedQuality() == quality.second && IsOldVoiceHeard(quality.second),
			"a map with sv_voicequality " + std::to_string(int(quality.first)) + " in VoiceTranscoder.cfg: the clients are told "
			+ std::to_string(quality.second) + " and hear each other");
	}
}

// ==================== PlaySound ====================

static void Append(Packet &bytes, const void *data, size_t size) {
	bytes.insert(bytes.end(), (const uint8_t *)data, (const uint8_t *)data + size);
}

// One chunk of a WAV file. The size in its header can be a wrong one
static Packet Chunk(const char *id, const Packet &content, uint32_t size) {
	Packet bytes;
	Append(bytes, id, 4);
	Append(bytes, &size, sizeof(size));
	Append(bytes, content.data(), content.size());
	return bytes;
}

static Packet Chunk(const char *id, const Packet &content) {
	return Chunk(id, content, uint32_t(content.size()));
}

static Packet FormatChunk(uint16_t formatTag, uint32_t sampleRate, uint16_t bitDepth) {
	const uint16_t channels = 1, blockSize = bitDepth / 8;
	const uint32_t bytesPerSecond = sampleRate * blockSize;
	Packet content;
	Append(content, &formatTag, sizeof(formatTag));
	Append(content, &channels, sizeof(channels));
	Append(content, &sampleRate, sizeof(sampleRate));
	Append(content, &bytesPerSecond, sizeof(bytesPerSecond));
	Append(content, &blockSize, sizeof(blockSize));
	Append(content, &bitDepth, sizeof(bitDepth));
	return Chunk("fmt ", content);
}

// The same with the extensible format tag: the real one is in the SubFormat
static Packet ExtensibleFormatChunk(uint16_t subFormat, uint32_t sampleRate, uint16_t bitDepth) {
	Packet chunk = FormatChunk(0xFFFE, sampleRate, bitDepth);
	Packet content(chunk.begin() + 8, chunk.end());
	content.resize(40);
	memcpy(&content[24], &subFormat, sizeof(subFormat));
	return Chunk("fmt ", content);
}

static Packet Wav(const std::vector<Packet> &chunks) {
	Packet content = {'W', 'A', 'V', 'E'};
	for (const auto &chunk : chunks) {
		Append(content, chunk.data(), chunk.size());
	}
	return Chunk("RIFF", content);
}

static Packet Bytes(const std::vector<int16_t> &samples) {
	Packet bytes;
	Append(bytes, samples.data(), samples.size() * sizeof(samples[0]));
	return bytes;
}

static void Play(const Packet &file) {
	const std::string path = std::string(GAME_FOLDER) + "/VTC_Test.wav";
	FILE *stream = fopen(path.c_str(), "wb");
	fwrite(file.data(), 1, file.size(), stream);
	fclose(stream);

	g_playSounds.clear();
	g_logLineCount = 0;
	g_lastLogLine.clear();
	// A search that never ends must fail the tests, not stall them
	fflush(stdout);
	alarm(5);
	g_voiceTranscoderAPI.PlaySound(0, "VTC_Test.wav");
	alarm(0);
	remove(path.c_str());
}

static size_t GetResampledCount(size_t sampleCount, uint32_t inSampleRate, uint32_t outSampleRate) {
	return size_t(ceil(double(sampleCount) * (double(outSampleRate) / double(inSampleRate))));
}

static std::vector<int16_t> Resample(const std::vector<int16_t> &samples, uint32_t inSampleRate, uint32_t outSampleRate) {
	const size_t resampledCount = GetResampledCount(samples.size(), inSampleRate, outSampleRate);
	std::vector<int16_t> resampled(resampledCount + GetResamplerRoom(samples.size()));
	SKP_Silk_resampler_state_struct resampler;
	SKP_Silk_resampler_init(&resampler, inSampleRate, outSampleRate);
	SKP_Silk_resampler(&resampler, resampled.data(), samples.data(), samples.size());
	resampled.resize(resampledCount);
	return resampled;
}

static void CheckPlayed(const Packet &file, const std::vector<int16_t> &samples, uint32_t sampleRate, const std::string &what) {
	const std::vector<int16_t> samples8k = Resample(samples, sampleRate, 8000), samples16k = Resample(samples, sampleRate, 16000);

	Play(file);
	bool isPlayed = g_playSounds.size() == 1 && g_logLineCount == 0 && g_playSounds[0].samples8k == samples8k && g_playSounds[0].samples16k == samples16k;
	Check(isPlayed, "PlaySound, " + what + ": " + std::to_string(samples.size()) + " samples are played"
		+ (g_logLineCount != 0 ? ", got: " + g_lastLogLine : ""));
	g_playSounds.clear();
}

static void CheckRefused(const Packet &file, const std::string &reason, const std::string &what) {
	Play(file);
	Check(g_playSounds.empty() && g_logLineCount == 1 && g_lastLogLine == "Skipped the sound VTC_Test.wav: " + reason,
		"PlaySound, " + what + " is refused, got: " + g_lastLogLine);
	g_playSounds.clear();
}

static void TestPlaySound() {
	const std::vector<int16_t> speech = Speech(16000, 0.5, 6000);
	const Packet data = Bytes(speech), format = FormatChunk(1, 16000, 16);

	CheckPlayed(Wav({format, Chunk("data", data)}), speech, 16000, "16 bits at 16000 Hz");
	const std::vector<int16_t> speech44k = Speech(44100, 0.5, 6000);
	CheckPlayed(Wav({FormatChunk(1, 44100, 16), Chunk("data", Bytes(speech44k))}), speech44k, 44100, "16 bits at 44100 Hz");
	const std::vector<int16_t> speech11k = Speech(11111, 2, 6000);
	CheckPlayed(Wav({FormatChunk(1, 11111, 16), Chunk("data", Bytes(speech11k))}), speech11k, 11111, "16 bits at the uncommon 11111 Hz");
	Packet data8;
	std::vector<int16_t> speech8;
	for (int16_t sample : Speech(8000, 0.5, 6000)) {
		data8.push_back(uint8_t(sample / 256 + 128));
		speech8.push_back(int16_t(sample / 256 * 256));
	}
	CheckPlayed(Wav({FormatChunk(1, 8000, 8), Chunk("data", data8)}), speech8, 8000, "8 bits at 8000 Hz");
	CheckPlayed(Wav({ExtensibleFormatChunk(1, 16000, 16), Chunk("data", data)}), speech, 16000, "the extensible format with PCM in it");

	Packet notWav;
	while (notWav.size() < 4096) {
		Append(notWav, "This is not a sound. ", 21);
	}
	CheckRefused(notWav, "it is not a WAV file", "a text");
	CheckRefused({}, "it is not a WAV file", "an empty file");
	CheckRefused(Wav({}), "it has no fmt chunk", "a WAV without chunks");
	CheckRefused(Wav({format}), "it has no data chunk", "a WAV that ends after the fmt chunk");
	CheckRefused(Wav({format, Chunk("LIST", {1, 2, 3, 4}, 0xFFFFFFF0), Chunk("data", data)}), "it has no data chunk", "a chunk longer than the file");
	CheckRefused(Wav({Chunk("data", data), format}), "it has no fmt chunk before the data chunk", "a data chunk before the fmt chunk");
	CheckRefused(Wav({Packet(format.begin(), format.end() - 2)}), "its fmt chunk is cut short", "a WAV that ends inside the fmt chunk");
	CheckRefused(Wav({format, Chunk("data", {1})}), "it has no samples", "a data chunk of one byte");
	for (uint32_t sampleRate : {0u, 7999u, 192001u, 0xFFFFFFFFu}) {
		CheckRefused(Wav({FormatChunk(1, sampleRate, 16), Chunk("data", data)}),
			"its sample rate of " + std::to_string(sampleRate) + " Hz cannot be converted", "a sample rate of " + std::to_string(sampleRate));
	}
	CheckRefused(Wav({FormatChunk(3, 16000, 32), Chunk("data", data)}), "its format is 3, only 1 (PCM) can be played", "the float format");
	CheckRefused(Wav({ExtensibleFormatChunk(3, 16000, 32), Chunk("data", data)}), "its format is 3, only 1 (PCM) can be played",
		"the extensible format with float in it");
	CheckRefused(Wav({FormatChunk(1, 16000, 24), Chunk("data", data)}), "it has 24 bits per sample, only 8 and 16 can be played", "24 bits per sample");

	const std::string text = "the data in this text is not the sound";
	CheckPlayed(Wav({format, Chunk("LIST", Packet(text.begin(), text.end())), Chunk("odd ", {1, 2, 3}), {0}, Chunk("data", data)}), speech, 16000,
		"other chunks before the data chunk");
	Packet oddData = data;
	oddData.push_back(1);
	CheckPlayed(Wav({format, Chunk("data", oddData)}), speech, 16000, "half a sample at the end");
	CheckPlayed(Wav({format, Chunk("data", data, 0xFFFFFFFF)}), speech, 16000, "a data size of 0xFFFFFFFF");
}

// The number of samples that the resampler writes: up to the last one that differs from what was in the buffer.
// A sample can be equal to that by chance, so there are two runs with a different value in it
static size_t GetWrittenCount(const std::vector<int16_t> &samples, size_t sampleCount, uint32_t inSampleRate, uint32_t outSampleRate) {
	const size_t FAR_MORE_ROOM = 2000;
	static std::vector<int16_t> resampled;
	size_t writtenCount = 0;
	for (int16_t untouched : {0x5555, 0x2AAA}) {
		resampled.assign(GetResampledCount(sampleCount, inSampleRate, outSampleRate) + FAR_MORE_ROOM, untouched);
		SKP_Silk_resampler_state_struct resampler;
		SKP_Silk_resampler_init(&resampler, inSampleRate, outSampleRate);
		SKP_Silk_resampler(&resampler, resampled.data(), samples.data(), sampleCount);

		size_t count = resampled.size();
		while (count > writtenCount && resampled[count - 1] == untouched) {
			count--;
		}
		writtenCount = count;
	}
	return writtenCount;
}

static void TestResamplerRoom() {
	// The samples too many add up over the length of a sound, so some rates are also tried with a long one
	const size_t LONG_SOUND = 100003;
	const std::vector<int16_t> speech = Speech(16000, 7, 6000);
	int caseCount = 0, outsideCount = 0, worstExcess = 0, smallestMargin = 1000;
	std::string worst;
	auto checkRoom = [&](size_t sampleCount, uint32_t inSampleRate, uint32_t outSampleRate) {
		int excess = int(GetWrittenCount(speech, sampleCount, inSampleRate, outSampleRate)) - int(GetResampledCount(sampleCount, inSampleRate, outSampleRate));
		int margin = int(GetResamplerRoom(sampleCount)) - excess;
		if (excess > worstExcess) {
			worstExcess = excess;
			worst = std::to_string(sampleCount) + " samples from " + std::to_string(inSampleRate) + " to " + std::to_string(outSampleRate) + " Hz";
		}
		smallestMargin = min(smallestMargin, margin);
		outsideCount += margin < 0;
		caseCount++;
	};
	for (uint32_t inSampleRate = 8000; inSampleRate <= 192000; inSampleRate++) {
		for (uint32_t outSampleRate : {8000, 16000}) {
			for (size_t sampleCount : {1, 300, 481, 1441, 3000}) {
				checkRoom(sampleCount, inSampleRate, outSampleRate);
			}
		}
	}
	std::vector<uint32_t> longSoundRates = {9078, 11111, 47997};
	for (uint32_t inSampleRate = 8001; inSampleRate <= 192000; inSampleRate += 1777) {
		longSoundRates.push_back(inSampleRate);
	}
	for (uint32_t inSampleRate : longSoundRates) {
		for (uint32_t outSampleRate : {8000, 16000}) {
			checkRoom(LONG_SOUND, inSampleRate, outSampleRate);
		}
	}
	Check(outsideCount == 0, "the resampler stays inside its room in " + std::to_string(caseCount) + " cases. It writes up to " + std::to_string(worstExcess)
		+ " samples too many (" + worst + "), and at least " + std::to_string(smallestMargin) + " samples of room are left");
}

int main() {
	StartEngine();

	TestVoiceBetweenBothKinds();
	TestLimit();
	TestPause();
	TestUnreadablePackets();
	TestSilkWithThreeFrames();
	TestLimitOfPacketsWithoutSound();
	TestLoudOldVoice();
	TestTwoOldTalkers();
	TestCodecAnnouncement();
	TestStatus();
	TestSilkRoom();
	TestVoiceQuality();
	TestPlaySound();
	TestResamplerRoom();

	printf(g_failedCount ? "%d FAILED\n" : "all right\n", g_failedCount);
	return g_failedCount != 0;
}
