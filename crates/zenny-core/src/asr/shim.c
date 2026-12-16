/*
 * Thin C bridge over the sherpa-onnx C API.
 *
 * The C API's configuration structs are deeply nested and change between
 * releases; writing their layout by hand in Rust would be fragile. This shim
 * includes the real header, lets the C compiler lay the structs out, and
 * exposes only the few calls the Rust side needs.
 */

#include "sherpa-onnx/c-api/c-api.h"

#include <stdlib.h>
#include <string.h>

static char *copy_string(const char *text)
{
    if (!text) {
        return NULL;
    }
    const size_t size = strlen(text) + 1;
    char *copy = (char *)malloc(size);
    if (copy) {
        memcpy(copy, text, size);
    }
    return copy;
}

/* Creates an offline SenseVoice recognizer, or NULL on failure. */
void *zenny_sensevoice_create(const char *model, const char *tokens,
                              const char *language, int use_itn, int threads,
                              int sample_rate, int feature_dim)
{
    SherpaOnnxOfflineRecognizerConfig config;
    memset(&config, 0, sizeof(config));
    config.feat_config.sample_rate = sample_rate;
    config.feat_config.feature_dim = feature_dim;
    config.model_config.sense_voice.model = model;
    config.model_config.sense_voice.language = language;
    config.model_config.sense_voice.use_itn = use_itn;
    config.model_config.tokens = tokens;
    config.model_config.provider = "cpu";
    config.model_config.num_threads = threads;
    config.decoding_method = "greedy_search";
    config.max_active_paths = 4;
    return (void *)SherpaOnnxCreateOfflineRecognizer(&config);
}

void zenny_sensevoice_destroy(void *recognizer)
{
    SherpaOnnxDestroyOfflineRecognizer(
        (const SherpaOnnxOfflineRecognizer *)recognizer);
}

/*
 * Transcribes mono float samples. Returns a malloc'd string the caller frees
 * with zenny_free_text, or NULL when the recognizer produced no result.
 */
char *zenny_sensevoice_transcribe(void *recognizer, const float *samples,
                                  int count, int sample_rate)
{
    const SherpaOnnxOfflineRecognizer *offline =
        (const SherpaOnnxOfflineRecognizer *)recognizer;
    const SherpaOnnxOfflineStream *stream = SherpaOnnxCreateOfflineStream(offline);
    if (!stream) {
        return NULL;
    }
    SherpaOnnxAcceptWaveformOffline(stream, sample_rate, samples, count);
    SherpaOnnxDecodeOfflineStream(offline, stream);
    const SherpaOnnxOfflineRecognizerResult *result =
        SherpaOnnxGetOfflineStreamResult(stream);
    char *text = result ? copy_string(result->text) : NULL;
    if (result) {
        SherpaOnnxDestroyOfflineRecognizerResult(result);
    }
    SherpaOnnxDestroyOfflineStream(stream);
    return text;
}

void zenny_free_text(char *text)
{
    free(text);
}
