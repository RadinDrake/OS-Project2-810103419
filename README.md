# پروژه ۲ سیستم عامل – «یک ثانیه از صدای شهر»

پردازش چندپردازه‌ای سیگنال‌های صوتی با `fork` و `pipe`: تشخیص نمونه‌های پرت (Stage 1)، نرمال‌سازی Min–Max (Stage 2) و پنجره‌بندی با workerهای موازی (Stage 3).

## ساخت و اجرا

```
make                                  # ساخت ./os_project2 (g++ -std=c++17)
./os_project2 input.txt               # W=44100, C=4
./os_project2 input.txt 10000 2       # W=10000, C=2
make test                             # تست‌های واحد + تست‌های end-to-end
make experiments                      # ساخت آزمایش‌های LEARNING.md در experiments/bin
make clean
```

آرگومان‌ها: `<input-file> [W] [C]`

| پارامتر | پیش‌فرض | بازه مجاز |
|---|---|---|
| W (اندازه پنجره) | 44100 | 2 تا 44100 |
| C (سقف worker همزمان) | 4 | 1 تا 4 |

W و C باید رشته‌ی صحیح دهدهی مثبت (فقط رقم) باشند؛ مقدار نامعتبر یا آرگومان اضافه یعنی خطا و کد خروج ۲. خروجی در `output.txt` در پوشه‌ی جاری نوشته می‌شود (قالب `ROW` / `CHUNK` طبق صورت پروژه، اعداد با شش رقم اعشار). پیام‌های خطا و اطلاعات فقط در `stderr` هستند.

## ساختار

```
src/main.cpp         main: چهار pipe، سه Stage، output.txt موقت و rename
src/stages.cpp       Stage 1 / 2 / 3 و workerها
src/protocol.cpp     پروتکل ارتباطی دودویی و read/write کامل
src/algorithms.cpp   اعتبارسنجی توکن، پرت‌ها، Min–Max، اصلاح پنجره
tests/               unit_algorithms.cpp، reference.py (مرجع مستقل)، run_tests.py
experiments/         سه آزمایش مستقل (fork، EOF، waitpid/deadlock)
```

## محدودیت‌ها و نکات

- فقط Linux با g++ و C++17؛ فقط `fork/pipe/read/write/close/waitpid/_exit` (بدون thread، socket، FIFO، shared memory).
- هر سطر حداکثر ۱۰۰٬۰۰۰ نمونه؛ هر عدد باید دقیقاً با regex صورت پروژه بخواند و قدر مطلقش ≤ 1e100 باشد. خطا با شماره‌ی سطر فیزیکی در stderr گزارش می‌شود و `output.txt` قبلی دست‌نخورده می‌ماند.
- سطر خالی یا فقط فضای سفید نادیده گرفته می‌شود و در `sequence` شمرده نمی‌شود (اما در شماره‌ی خط فیزیکیِ پیام خطا شمرده می‌شود).
- `OS2_TRACE=1` (متغیر محیطی اختیاری) هر ساخت و جمع‌آوری worker را در stderr چاپ می‌کند؛ `make test` از آن برای بررسی سقف C و «یک worker به ازای هر پنجره» استفاده می‌کند.
- ورودی‌های نمونه‌ی ارائه‌شده با پروژه (`input.txt`) در تست‌ها استفاده می‌شود (در صورت وجود در ریشه‌ی مخزن).
