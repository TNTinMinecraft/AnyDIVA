#include "catalog.h"

#include <jni.h>

#include <array>
#include <stdexcept>

#include <SDL3/SDL.h>

#include "resources/asset_io.h"

namespace anydiva::android {
namespace {
// SDL attaches the calling thread. Release local references even on a long-lived SDL_main thread.
struct Activity {
  JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
  jobject object = nullptr;

  Activity() {
    if (!env || env->PushLocalFrame(12) < 0)
      throw std::runtime_error("无法访问 Android 运行环境");
    object = static_cast<jobject>(SDL_GetAndroidActivity());
  }

  ~Activity() { env->PopLocalFrame(nullptr); }

  jmethodID Method(const char* name, const char* signature) const {
    auto type = object ? env->GetObjectClass(object) : nullptr;
    auto id = type ? env->GetMethodID(type, name, signature) : nullptr;
    if (!id) {
      env->ExceptionClear();
      throw std::runtime_error("Android 目录接口不可用");
    }
    return id;
  }

  void Check() const {
    if (env->ExceptionCheck()) {
      env->ExceptionDescribe();
      env->ExceptionClear();
      throw std::runtime_error("无法访问游戏目录");
    }
  }
};

// 错误消息使用标准 UTF-8 字节，避免 JNI 修改版 UTF-8 丢失非 BMP 字符。
std::string Text(JNIEnv* env, jbyteArray bytes) {
  const auto n = env->GetArrayLength(bytes);
  std::string text(n, '\0');
  env->GetByteArrayRegion(bytes, 0, n, reinterpret_cast<jbyte*>(text.data()));
  return text;
}

void Mount(JNIEnv* env, Catalog& next, jobjectArray names,
           jintArray descriptors) {
  auto count = env->GetArrayLength(names);
  if (count < 1 || count > 4 || env->GetArrayLength(descriptors) != count)
    throw std::invalid_argument("Invalid CPK list");
  std::array<jint, 4> fds{};
  env->GetIntArrayRegion(descriptors, 0, count, fds.data());
  auto files = std::make_shared<CpkFiles>();
  for (int i = 0; i < count; ++i) {
    auto name = static_cast<jstring>(env->GetObjectArrayElement(names, i));
    if (!name || env->GetStringLength(name) > 64)
      throw std::invalid_argument("Invalid CPK name");
    std::array<char, 193> key{};
    env->GetStringUTFRegion(name, 0, env->GetStringLength(name), key.data());
    files->Add(key.data(), fds[i]);
    next.packages += fds[i] >= 0;
    next.dlc_files += std::string_view(key.data()).starts_with("diva_dlc");
  }
  next.files = std::move(files);
  AssetOptions options;
  options.language = next.language;
  options.dlc = next.dlc;
  options.mods = false;
  auto rom = Rom::Open(next.files, options);
  if (rom.songs.empty())
    throw std::runtime_error("没有可用曲目，请检查资源和 DLC 设置");
  next.rom = std::move(rom);
}
}  // namespace

extern "C" JNIEXPORT jbyteArray JNICALL
Java_io_github_anydiva_MainActivity_mount(JNIEnv* env, jobject, jlong job,
                                          jobjectArray names,
                                          jintArray descriptors) {
  try {
    Mount(env, *reinterpret_cast<Catalog*>(job), names, descriptors);
    return nullptr;
  } catch (const std::exception& error) {
    const std::string_view message(error.what());
    auto bytes = env->NewByteArray(jsize(message.size()));
    if (bytes)
      env->SetByteArrayRegion(bytes, 0, jsize(message.size()),
                              reinterpret_cast<const jbyte*>(message.data()));
    return bytes;
  }
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_anydiva_MainActivity_directoryResult(JNIEnv*, jobject,
                                                    jboolean granted) {
  SDL_Event event{};
  event.type = SDL_EVENT_USER;
  event.user.code = granted;
  SDL_PushEvent(&event);
}

void PickDirectory() {
  Activity activity;
  auto method = activity.Method("pickDirectory", "()V");
  activity.env->CallVoidMethod(activity.object, method);
  activity.Check();
}

Catalog LoadCatalog(const std::string& language, bool dlc) {
  Catalog next;
  next.language = language;
  next.dlc = dlc;
  Activity activity;
  auto method = activity.Method("openCatalog", "(JZ)[B");
  auto* env = activity.env;
  // 工作线程同步借用 next 和文件描述符，只有成功返回的完整挂载才会交给 UI。
  auto message = static_cast<jbyteArray>(env->CallObjectMethod(
      activity.object, method, reinterpret_cast<jlong>(&next), jboolean(dlc)));
  activity.Check();
  if (message)
    next.notice = Text(env, message);
  if (next.rom.songs.empty())
    throw std::runtime_error(next.notice.empty() ? "无法读取曲库"
                                                 : next.notice);
  if (next.notice.empty()) {
    if (dlc && next.dlc_files == 1)
      next.notice =
          "DLC 包不完整，请同时放入 diva_dlc00.cpk 和 diva_dlc00_region.cpk。";
    else if (!next.rom.warnings.empty())
      next.notice = next.rom.warnings.front();
  }
  return next;
}
}  // namespace anydiva::android
