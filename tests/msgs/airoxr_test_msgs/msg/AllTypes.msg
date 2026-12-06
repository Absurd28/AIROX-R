# Test-only message covering every field kind msggen supports. The field order
# is chosen so that alignment padding appears before 2-, 4- and 8-byte values.

uint8 MODE_A=1
int64 MOST_NEGATIVE=-9223372036854775808
float64 PI=3.14159
string GREETING="hi # this is not a comment"
bool ENABLED=true

bool flag
byte b
char c
int8 i8
uint8 u8
int16 i16
uint16 u16
int32 i32
uint32 u32
int64 i64
uint64 u64
float32 f32
float64 f64
string text
string<=8 short_text
uint8[3] fixed_bytes
float64[2] fixed_doubles
string[2] fixed_strings
int32[] numbers
int16[<=4] bounded_numbers
bool[] flags
string[] words
string<=5[<=3] short_words
Inner inner
Inner[] inners
Inner[2] inner_pair
builtin_interfaces/Time stamp
uint8 last
