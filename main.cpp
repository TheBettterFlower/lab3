#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
using namespace std;

using Samples = vector<int16_t>;
constexpr uint32_t RATE = 44100;

#pragma pack(push, 1)
struct WavHeader {
    char riff[4] = {'R', 'I', 'F', 'F'};
    uint32_t chunkSize = 36;
    char wave[4] = {'W', 'A', 'V', 'E'};
    char fmt[4] = {'f', 'm', 't', ' '};
    uint32_t fmtSize = 16;
    uint16_t format = 1, channels = 1;
    uint32_t rate = RATE, byteRate = RATE * 2;
    uint16_t align = 2, bits = 16;
    char data[4] = {'d', 'a', 't', 'a'};
    uint32_t bytes = 0;
};

struct FmtChunk {
    uint16_t format;
    uint16_t channels;
    uint32_t rate;
    uint32_t byteRate;
    uint16_t align;
    uint16_t bits;
};
#pragma pack(pop)
static_assert(sizeof(WavHeader) == 44, "WavHeader must be 44 bytes");
static_assert(sizeof(FmtChunk) == 16, "FmtChunk must be 16 bytes");

bool write_wav(const string& path, const Samples& data, uint32_t rate) {
    if (data.size() > (UINT32_MAX - 36) / 2) return false;
    WavHeader h;
    h.rate = rate;
    h.byteRate = 2 * rate;
    h.bytes = static_cast<uint32_t>(2 * data.size());
    h.chunkSize = 36 + h.bytes;
    ofstream out(path, ios::binary);
    out.write(reinterpret_cast<const char*>(&h), sizeof h);
    out.write(reinterpret_cast<const char*>(data.data()), h.bytes);
    out.close();
    return !out.fail();
}

bool read_wav(const string& path, Samples& data, uint32_t& rate) {
    ifstream in(path, ios::binary);
    if (!in.is_open()) return false;

    in.seekg(0, ios::end);
    streamoff fileEnd = in.tellg();
    if (fileEnd < 44) return false;
    uint64_t fileSize = static_cast<uint64_t>(fileEnd);
    in.seekg(0, ios::beg);

    char riff[4] = {};
    uint32_t riffSize = 0;
    char wave[4] = {};
    if (!in.read(riff, 4) ||
        !in.read(reinterpret_cast<char*>(&riffSize), 4) ||
        !in.read(wave, 4)) {
        return false;
    }
    if (string(riff, 4) != "RIFF" || string(wave, 4) != "WAVE") return false;
    if (riffSize < 36 || static_cast<uint64_t>(riffSize) + 8 != fileSize) return false;

    bool hasFmt = false;
    bool hasData = false;
    uint64_t dataOffset = 0;
    uint32_t dataBytes = 0;
    uint32_t foundRate = 0;

    uint64_t pos = 12;
    while (pos + 8 <= fileSize) {
        char chunkId[4] = {};
        uint32_t chunkSize = 0;
        in.seekg(static_cast<streamoff>(pos), ios::beg);
        if (!in.read(chunkId, 4) || !in.read(reinterpret_cast<char*>(&chunkSize), 4)) return false;

        uint64_t payloadPos = pos + 8;
        if (chunkSize > fileSize - payloadPos) return false;

        string id(chunkId, 4);
        if (id == "fmt ") {
            if (chunkSize < sizeof(FmtChunk)) return false;
            FmtChunk fmt{};
            if (!in.read(reinterpret_cast<char*>(&fmt), sizeof fmt)) return false;
            if (fmt.format != 1 || fmt.channels != 1 || fmt.bits != 16 || fmt.align != 2 ||
                !fmt.rate || fmt.rate > UINT32_MAX / 2 || fmt.byteRate != 2 * fmt.rate) {
                return false;
            }
            foundRate = fmt.rate;
            hasFmt = true;
        } else if (id == "data") {
            if (!chunkSize || (chunkSize % 2) != 0 || chunkSize > UINT32_MAX - 36) return false;
            dataOffset = payloadPos;
            dataBytes = chunkSize;
            hasData = true;
        }

        uint64_t step = 8ULL + chunkSize + (chunkSize % 2);
        if (step > fileSize - pos) break;
        pos += step;
    }

    if (!hasFmt || !hasData) return false;
    in.seekg(static_cast<streamoff>(dataOffset), ios::beg);
    rate = foundRate;
    data.resize(dataBytes / 2);
    return in.read(reinterpret_cast<char*>(data.data()), dataBytes) &&
           in.gcount() == static_cast<streamsize>(dataBytes);
}

bool ends_with_ci(const string& s, const string& suffix) {
    if (s.size() < suffix.size()) return false;
    size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (tolower(static_cast<unsigned char>(s[off + i])) !=
            tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

bool is_generated_wav(const string& name) {
    if (name == "input.wav" || name == "clip.wav" ||
        name == "volume.wav" || name == "output.wav" ||
        name == "converted_input.wav") {
        return true;
    }
    return ends_with_ci(name, "_input.wav") ||
           ends_with_ci(name, "_volume.wav") ||
           ends_with_ci(name, "_output.wav");
}

bool is_supported_audio(const string& name) {
    return ends_with_ci(name, ".wav") || ends_with_ci(name, ".mp3") ||
           ends_with_ci(name, ".m4a") || ends_with_ci(name, ".aac") ||
           ends_with_ci(name, ".aiff") || ends_with_ci(name, ".caf") ||
           ends_with_ci(name, ".flac");
}

vector<string> find_user_tracks() {
    vector<string> tracks;
    DIR* dir = opendir(".");
    if (!dir) return tracks;
    while (dirent* ent = readdir(dir)) {
        string name = ent->d_name;
        if (name.empty() || name[0] == '.') continue;
        if (!is_supported_audio(name) || is_generated_wav(name)) continue;
        struct stat st{};
        if (stat(name.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        tracks.push_back(name);
    }
    closedir(dir);
    sort(tracks.begin(), tracks.end());
    return tracks;
}

bool convert_to_wav(const string& src, const string& dst) {
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        string bin = "/usr/bin/afconvert";
        string fFlag = "-f", waveFmt = "WAVE";
        string dFlag = "-d", pcmFmt = "LEI16@44100";
        string cFlag = "-c", mono = "1";
        string srcCopy = src, dstCopy = dst;
        char* const argv[] = {
            &bin[0], &fFlag[0], &waveFmt[0], &dFlag[0], &pcmFmt[0],
            &cFlag[0], &mono[0], &srcCopy[0], &dstCopy[0], nullptr
        };
        execv(bin.c_str(), argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int16_t clamp(double x) {
    if (x <= -32768.0) return -32768;
    if (x >= 32767.0) return 32767;
    return static_cast<int16_t>(x);
}

Samples make_sine(double freq, double seconds, double amp) {
    if (seconds <= 0.0) return {};
    const double pi = acos(-1.0);
    Samples data(static_cast<size_t>(lround(RATE * seconds)));
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = clamp(32767 * amp * sin(2 * pi * freq * i / RATE));
    return data;
}

void change_volume(Samples& data, double gain) {
    for (auto& sample : data)
        sample = clamp(sample * gain);
}

void apply_fade(Samples& data, size_t m) {
    m = min(m, data.size() / 2);
    for (size_t i = 0; i < m; ++i) {
        double gain = m == 1 ? 0.0 : double(i) / (m - 1);
        size_t j = data.size() - 1 - i;
        data[i] = clamp(data[i] * gain);
        data[j] = clamp(data[j] * gain);
    }
}

void degrade_audio(Samples& data, double overdrive, size_t downsampleFactor, int quantStep, double outScale) {
    if (downsampleFactor < 1) downsampleFactor = 1;
    if (quantStep < 1) quantStep = 1;
    int16_t held = 0;
    for (size_t i = 0; i < data.size(); ++i) {
        if (i % downsampleFactor == 0) {
            int16_t clipped = clamp(data[i] * overdrive);
            int quantized = static_cast<int>(lround(static_cast<double>(clipped) / quantStep)) * quantStep;
            held = clamp(quantized * outScale);
        }
        data[i] = held;
    }
}

bool process_audio_file(const string& inputPath, const string& wavCopyPath,
                        const string& volOut, const string& fadeOut,
                        double gain, double fadeSeconds, bool degrade) {
    Samples data;
    uint32_t rate = 0;
    bool loaded = false;
    if (ends_with_ci(inputPath, ".wav")) {
        loaded = read_wav(inputPath, data, rate);
    }
    if (!loaded && inputPath != wavCopyPath) {
        if (!convert_to_wav(inputPath, wavCopyPath)) {
            cerr << "Не удалось декодировать файл: " << inputPath << "\n";
            return false;
        }
        loaded = read_wav(wavCopyPath, data, rate);
    }
    if (!loaded) {
        cerr << "Нужен PCM mono 16 бит WAV (или совместимое аудио через afconvert)\n";
        return false;
    }

    Samples volData = data;
    change_volume(volData, gain);
    if (!write_wav(volOut, volData, rate)) return false;

    Samples outData = degrade ? data : volData;
    if (degrade) {
        degrade_audio(outData, 10.0, 14, 4096, 0.65);
    }
    size_t fadeSamples = static_cast<size_t>(lround(rate * fadeSeconds));
    apply_fade(outData, fadeSamples);
    if (!write_wav(fadeOut, outData, rate)) return false;

    cout << inputPath << ": " << outData.size() << " семплов, " << rate
         << " Гц -> " << volOut << ", " << fadeOut << "\n";
    return true;
}

int main(int argc, char** argv) {
    if (argc > 1) {
        bool isExtNonWav = !ends_with_ci(argv[1], ".wav");
        if (!process_audio_file(argv[1], "converted_input.wav", "volume.wav", "output.wav",
                                0.5, isExtNonWav ? 2.0 : 0.25, isExtNonWav)) {
            return 1;
        }
        return 0;
    }

    if (!write_wav("input.wav", make_sine(440, 2, 0.4), RATE) ||
        !write_wav("clip.wav", make_sine(440, 2, 2), RATE)) {
        cerr << "Ошибка записи исходных файлов\n";
        return 1;
    }
    if (!process_audio_file("input.wav", "input.wav", "volume.wav", "output.wav", 0.5, 0.25, false)) {
        return 1;
    }

    vector<string> tracks = find_user_tracks();
    for (size_t i = 0; i < tracks.size(); ++i) {
        string prefix = (tracks.size() == 1) ? "track" : ("track" + to_string(i + 1));
        if (!process_audio_file(tracks[i], prefix + "_input.wav",
                                prefix + "_volume.wav", prefix + "_output.wav", 0.5, 2.0, true)) {
            return 1;
        }
    }
    return 0;
}
