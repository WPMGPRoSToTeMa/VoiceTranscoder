#pragma once

#include "VoiceCodec.h"
#include <SKP_Silk_SDK_API.h>

class VoiceCodec_SILK final : public VoiceCodec {
public:
	static const size_t MAX_INPUTFRAMES = 5;
	static const size_t FRAMELENGTHMS = 20;
	// The library writes a frame of up to 24 kHz before it turns it into the sample rate of the result
	static const size_t MAX_DECODED_SAMPLES = 24 * FRAMELENGTHMS;

	VoiceCodec_SILK(size_t quality);
	virtual ~VoiceCodec_SILK() final;
	// Reinitialization without recreating object
	virtual void ChangeQuality(size_t quality) override final;
	virtual void ResetState() override final;
	virtual size_t Encode(const int16_t *rawSamples, size_t rawSampleCount, uint8_t *encodedBytes, size_t maxEncodedBytes) override final;
	virtual bool Decode(const uint8_t *encodedBytes, size_t encodedBytesCount, int16_t *rawSamples, size_t maxRawSamples, size_t &rawSampleCount) override final;

private:
	void *m_encState;
	SKP_SILK_SDK_EncControlStruct m_encControl;
	void *m_decState;
	SKP_SILK_SDK_DecControlStruct m_decControl;
	size_t m_minSamples;
	size_t m_sampleRate;
};