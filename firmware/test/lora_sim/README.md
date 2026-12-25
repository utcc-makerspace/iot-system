# จำลองลิงก์ LoRa บนคอมพิวเตอร์

ทดสอบ `src/lora_proto.h`, `src/lora_crypto.h` และ `src/tube_core.h` (อ่าน A02YYUW, ระดับน้ำ, กฎปั๊ม) ซึ่งเป็นโค้ดเดียวกับบนบอร์ด บนช่องสัญญาณจำลองที่มีการชนกันและแพ็กเก็ตหาย
ไม่ได้ทดสอบโมดูลวิทยุ การต่อสาย หรือระยะทางจริง

Linux (Ubuntu 24.04): ต้องใช้ mbedTLS 2.28

    sudo apt install g++ libmbedtls-dev
    g++ -std=c++17 -O1 sim.cpp -lmbedcrypto -o sim && ./sim
