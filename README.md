# File Server for Windows

অ্যান্ড্রয়েড **File Server** অ্যাপের উইন্ডোজ ভার্সন। পিসি চালু রেখে ফোন বা অন্য কম্পিউটারের ব্রাউজার থেকে ফাইল দেখা, ডাউনলোড, আপলোড ও ম্যানেজ করা যায় (একই Wi-Fi / নেটওয়ার্কে)।

## ওয়েব ইন্টারফেসে কী দেখা যায়
- **User folder** – বর্তমান উইন্ডোজ ইউজারের ফোল্ডার (যেমন `C:\Users\Rahim`), আলাদা সেকশনে।
- **Drives** – পিসিতে মাউন্ট করা সব ড্রাইভ: C:, D:, USB, DVD, ম্যাপ করা নেটওয়ার্ক ড্রাইভ, এবং ফোল্ডারে মাউন্ট করা ভলিউম। প্রতিটির খালি/মোট জায়গাসহ।
- ফোল্ডার ও ফাইল: ব্রাউজ, সার্চ, প্রিভিউ (ছবি/ভিডিও/অডিও/PDF/টেক্সট), টেক্সট এডিট, থাম্বনেইল, ড্র্যাগ-ড্রপ আপলোড, ডাউনলোড (ফোল্ডার ZIP হয়ে), রিনেম, কপি/কাট/পেস্ট, ডিলিট (Recycle Bin-এ), ZIP তৈরি ও Unzip।

## ব্যবহার
1. Releases পেজ থেকে `FileServer-Setup-x.y.z.exe` (ইনস্টলার) অথবা `...-portable.zip` নামান।
2. অ্যাপ খুলে **Start server** চাপুন। প্রথমবার Windows Firewall প্রশ্ন করলে **Private networks** Allow করুন (অথবা অ্যাপের *Allow in Windows Firewall* বাটন)।
3. ফোনের ব্রাউজারে অ্যাপে দেখানো লিঙ্ক খুলুন বা QR স্ক্যান করুন।

সেটিংস: পোর্ট, পাসওয়ার্ড, ড্রাইভ/ইউজার ফোল্ডার শেয়ার চালু-বন্ধ, **Read-only mode**, Recycle Bin, অ্যাপ খুললে অটো-স্টার্ট, Windows-এর সাথে স্টার্ট, ট্রে-তে চলা।

> ⚠️ সংযোগ সাধারণ HTTP। শুধু বিশ্বস্ত নেটওয়ার্কে চালান এবং সব ড্রাইভ খোলা থাকে বলে পাসওয়ার্ড দিন।

## GitHub-এ অটো বিল্ড ও রিলিজ
`.github/workflows/build.yml` প্রতিটি `main`/`master` পুশে:
1. Qt 6 + MSVC দিয়ে বিল্ড করে, 2. windeployqt দিয়ে DLL যোগ করে, 3. ইনস্টলার (Inno Setup) ও portable ZIP বানায়, 4. **নতুন GitHub Release** প্রকাশ করে (ভার্সন = `VERSION` ফাইল + রান নম্বর, যেমন `v1.0.7`)।

নির্দিষ্ট ভার্সন চাইলে `git tag v2.0.0 && git push origin v2.0.0`। মেজর/মাইনর বদলাতে `VERSION` ফাইল এডিট করুন।
রিপোজিটরিতে *Settings → Actions → General → Workflow permissions → Read and write* থাকতে হবে।

## কাঠামো
| ফোল্ডার | কাজ |
|---|---|
| `src/core` | Qt-মুক্ত C++17 সার্ভার: HTTP, ফাইল API, ZIP/Unzip (নিজস্ব inflate), ড্রাইভ শনাক্তকরণ |
| `src/gui` | Qt 6 Widgets GUI: স্ট্যাটাস, QR, সেটিংস, ট্রে |
| `web` | ব্রাউজার UI (`index.html`) |
| `tests` | `test_server.py` – সার্ভারের অটোমেটেড টেস্ট (`-DBUILD_CLI=ON` দিয়ে `FileServerCli` বানিয়ে চালান) |

লোকাল বিল্ড: `cmake -S . -B build -DCMAKE_PREFIX_PATH=<Qt6 path>` তারপর `cmake --build build --config Release`।
