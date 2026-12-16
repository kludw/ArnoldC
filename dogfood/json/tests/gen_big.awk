# gen_big.awk - the big-input document of the dogfood/json tests (run.sh):
#   awk -v n=RECORDS -f gen_big.awk > big.json
# writes a deterministic JSON document of n records (about 330 bytes each;
# run.sh uses 16000, a little over 5 MiB) in the exact form `json --compact`
# prints, so `json --compact big.json` must reproduce it byte for byte: no
# whitespace, raw UTF-8 (written as octal escapes here), only the escapes
# \" \\ \n \t \u00XX, and numbers in several valid spellings (kept as text).
BEGIN {
    if (n == "") n = 16000
    printf "{\"generator\":\"gen_big.awk\",\"records\":["
    for (i = 0; i < n; i++) {
        if (i > 0) printf ","
        printf "{\"id\":%d,\"name\":\"T-800 unit %d\",\"price\":%d.%02d,", i, i, (i * 7) % 1000, i % 100
        printf "\"ratio\":-%d.25e-%d,\"big\":%d%d%d,", i % 50, i % 9, i + 1, i, i
        printf "\"tags\":[\"cyborg\",\"model \\\"101\\\"\",\"\303\251\342\202\254\360\237\230\200\"],"
        printf "\"active\":true,\"lost\":false,\"parent\":null,"
        printf "\"path\":\"C:\\\\skynet\\\\%d\",", i
        printf "\"lines\":\"I'll be back\\nhasta la vista\\tbaby\\u0001\","
        printf "\"coords\":[%d,-%d,0,1E%d],", i, i * 3, i % 30
        printf "\"meta\":{\"empty\":{},\"list\":[],\"deep\":[[[%d]]],\"z\":\"last\"}}", i
    }
    printf "]}\n"
}
