#include <stdint.h>
#include <stdbool.h>
// 128-bit machine values: vector registers and wide arithmetic.
typedef unsigned __int128 uint128_t;
typedef __int128 int128_t;
uint64_t sub_1e98(); // 0x1e98
uint64_t sub_1f3c(); // 0x1f3c
extern const uint64_t __entry_sp;
#include "xdec_helpers.h"

uint64_t sub_20dc(uint64_t arg1, uint64_t* arg2, void* arg3) {
  uint128_t var_158; // sp-344
  uint64_t var_160; // sp-352
  uint64_t var_588; // sp-1416
  uint64_t var_590; // sp-1424
  uint64_t var_598; // sp-1432
  uint64_t var_5c0; // sp-1472
  uint64_t var_5d0; // sp-1488
  uint64_t var_5d8; // sp-1496
  uint64_t var_5e0; // sp-1504
  uint64_t var_5e8; // sp-1512
  uint64_t var_5f0; // sp-1520
  uint64_t var_5f8; // sp-1528
  uint64_t var_600; // sp-1536
  uint64_t var_608; // sp-1544
  uint64_t var_610; // sp-1552
  uint64_t var_640; // sp-1600
  uint64_t t0, t1, t2, t3, t6, t8, t9, t10, t11, t12, t13, t15;
  uint64_t t18, t19, t20, t21, t22, t23, t24, t25, t26, t27, t28, t29;
  uint64_t t30, t31, t32, t33, t34, t35, t36, t37, t38, t39, t40, t41;
  uint64_t t42, t43, t44, t45, t46, t47, t48, t49, t50, t51, t52, t53;
  uint64_t t54, t55, t56, t57, t58, t59, t60, t61, t62, t63, t64, t65;
  uint64_t t66, t68, t69, t70, t71, t72, t73, t74, t75, t76, t77, t78;
  uint64_t t79, t80, t81, t82, t83, t84, t85, t86, t87, t88, t89, t90;
  uint64_t t91, t92, t93, t94, t95, t96, t97, t98, t99, t100, t101, t102;
  uint64_t t103, t104, t105, t106, t107, t109, t110, t111, t112, t113, t114, _cse1;
  uint64_t _cse0, _cse6, _cse5, _cse4, _cse3, _cse9, _cse8, _cse7, _cse2, _cse14, _cse13, _cse12;
  uint64_t _cse11, _cse10, _cse19, _cse18, _cse17, _cse16, _cse15, _cse21, _cse20, _cse23, _cse22, _cse25;
  uint64_t _cse24, _cse30, _cse29, _cse28, _cse27, _cse33, _cse32, _cse31, _cse26, _cse38, _cse37, _cse36;
  uint64_t _cse35, _cse34, _cse42, _cse41, _cse40, _cse45, _cse44, _cse43, _cse39, _cse50, _cse49, _cse48;
  uint64_t _cse47, _cse46, _cse54, _cse53, _cse52, _cse57, _cse56, _cse55, _cse51, _cse62, _cse61, _cse60;
  uint64_t _cse59, _cse58, _cse69, _cse68, _cse67, _cse66, _cse72, _cse71, _cse70, _cse65, _cse77, _cse76;
  uint64_t _cse75, _cse74, _cse73, _cse64, _cse63, _cse83, _cse82, _cse81, _cse86, _cse85, _cse84, _cse80;
  uint64_t _cse91, _cse90, _cse89, _cse88, _cse87, _cse79, _cse92, _cse78, _cse98, _cse97, _cse96, _cse101;
  uint64_t _cse100, _cse99, _cse95, _cse106, _cse105, _cse104, _cse103, _cse102, _cse94, _cse107, _cse93, _cse114;
  uint64_t _cse113, _cse112, _cse111, _cse117, _cse116, _cse115, _cse110, _cse122, _cse121, _cse120, _cse119, _cse118;
  uint64_t _cse109, _cse108, _cse128, _cse127, _cse126, _cse131, _cse130, _cse129, _cse125, _cse136, _cse135, _cse134;
  uint64_t _cse133, _cse132, _cse124, _cse137, _cse123, _cse143, _cse142, _cse141, _cse146, _cse145, _cse144, _cse140;
  uint64_t _cse151, _cse150, _cse149, _cse148, _cse147, _cse139, _cse152, _cse138, _cse159, _cse158, _cse157, _cse156;
  uint64_t _cse162, _cse161, _cse160, _cse155, _cse167, _cse166, _cse165, _cse164, _cse163, _cse154, _cse153, _cse173;
  uint64_t _cse172, _cse171, _cse176, _cse175, _cse174, _cse170, _cse181, _cse180, _cse179, _cse178, _cse177, _cse169;
  uint64_t _cse182, _cse168, _cse188, _cse187, _cse186, _cse191, _cse190, _cse189, _cse185, _cse196, _cse195, _cse194;
  uint64_t _cse193, _cse192, _cse184, _cse197, _cse183, _cse204, _cse203, _cse202, _cse201, _cse207, _cse206, _cse205;
  uint64_t _cse200, _cse212, _cse211, _cse210, _cse209, _cse208, _cse199, _cse198, _cse218, _cse217, _cse216, _cse221;
  uint64_t _cse220, _cse219, _cse215, _cse226, _cse225, _cse224, _cse223, _cse222, _cse214, _cse227, _cse213, _cse233;
  uint64_t _cse232, _cse231, _cse236, _cse235, _cse234, _cse230, _cse241, _cse240, _cse239, _cse238, _cse237, _cse229;
  uint64_t _cse242, _cse228, _cse249, _cse248, _cse247, _cse246, _cse252, _cse251, _cse250, _cse245, _cse257, _cse256;
  uint64_t _cse255, _cse254, _cse253, _cse244, _cse243, _cse263, _cse262, _cse261, _cse266, _cse265, _cse264, _cse260;
  uint64_t _cse271, _cse270, _cse269, _cse268, _cse267, _cse259, _cse272, _cse258, _cse278, _cse277, _cse276, _cse281;
  uint64_t _cse280, _cse279, _cse275, _cse286, _cse285, _cse284, _cse283, _cse282, _cse274, _cse287, _cse273, _cse294;
  uint64_t _cse293, _cse292, _cse291, _cse297, _cse296, _cse295, _cse290, _cse302, _cse301, _cse300, _cse299, _cse298;
  uint64_t _cse289, _cse288, _cse308, _cse307, _cse306, _cse311, _cse310, _cse309, _cse305, _cse316, _cse315, _cse314;
  uint64_t _cse313, _cse312, _cse304, _cse317, _cse303, _cse323, _cse322, _cse321, _cse326, _cse325, _cse324, _cse320;
  uint64_t _cse331, _cse330, _cse329, _cse328, _cse327, _cse319, _cse332, _cse318, _cse339, _cse338, _cse337, _cse336;
  uint64_t _cse342, _cse341, _cse340, _cse335, _cse347, _cse346, _cse345, _cse344, _cse343, _cse334, _cse333, _cse353;
  uint64_t _cse352, _cse351, _cse356, _cse355, _cse354, _cse350, _cse361, _cse360, _cse359, _cse358, _cse357, _cse349;
  uint64_t _cse362, _cse348, _cse368, _cse367, _cse366, _cse371, _cse370, _cse369, _cse365, _cse376, _cse375, _cse374;
  uint64_t _cse373, _cse372, _cse364, _cse377, _cse363, _cse384, _cse383, _cse382, _cse381, _cse387, _cse386, _cse385;
  uint64_t _cse380, _cse392, _cse391, _cse390, _cse389, _cse388, _cse379, _cse378, _cse398, _cse397, _cse396, _cse401;
  uint64_t _cse400, _cse399, _cse395, _cse406, _cse405, _cse404, _cse403, _cse402, _cse394, _cse407, _cse393, _cse413;
  uint64_t _cse412, _cse411, _cse416, _cse415, _cse414, _cse410, _cse421, _cse420, _cse419, _cse418, _cse417, _cse409;
  uint64_t _cse422, _cse408, _cse423, _cse430, _cse429, _cse428, _cse427, _cse433, _cse432, _cse431, _cse426, _cse438;
  uint64_t _cse437, _cse436, _cse435, _cse434, _cse425, _cse424, _cse444, _cse443, _cse442, _cse447, _cse446, _cse445;
  uint64_t _cse441, _cse452, _cse451, _cse450, _cse449, _cse448, _cse440, _cse453, _cse439, _cse459, _cse458, _cse457;
  uint64_t _cse462, _cse461, _cse460, _cse456, _cse467, _cse466, _cse465, _cse464, _cse463, _cse455, _cse468, _cse454;
  uint64_t _cse475, _cse474, _cse473, _cse472, _cse478, _cse477, _cse476, _cse471, _cse483, _cse482, _cse481, _cse480;
  uint64_t _cse479, _cse470, _cse469, _cse489, _cse488, _cse487, _cse492, _cse491, _cse490, _cse486, _cse497, _cse496;
  uint64_t _cse495, _cse494, _cse493, _cse485, _cse498, _cse484, _cse504, _cse503, _cse502, _cse507, _cse506, _cse505;
  uint64_t _cse501, _cse512, _cse511, _cse510, _cse509, _cse508, _cse500, _cse513, _cse499, _cse520, _cse519, _cse518;
  uint64_t _cse517, _cse523, _cse522, _cse521, _cse516, _cse528, _cse527, _cse526, _cse525, _cse524, _cse515, _cse514;
  uint64_t _cse534, _cse533, _cse532, _cse537, _cse536, _cse535, _cse531, _cse542, _cse541, _cse540, _cse539, _cse538;
  uint64_t _cse530, _cse543, _cse529, _cse549, _cse548, _cse547, _cse552, _cse551, _cse550, _cse546, _cse557, _cse556;
  uint64_t _cse555, _cse554, _cse553, _cse545, _cse558, _cse544, _cse559, _cse564, _cse563, _cse562, _cse561, _cse567;
  uint64_t _cse566, _cse565, _cse560, _cse572, _cse571, _cse570, _cse569, _cse568, _cse576, _cse575, _cse574, _cse579;
  uint64_t _cse578, _cse577, _cse573, _cse584, _cse583, _cse582, _cse581, _cse580, _cse588, _cse587, _cse586, _cse591;
  uint64_t _cse590, _cse589, _cse585, _cse596, _cse595, _cse594, _cse593, _cse592;
  uint64_t* t4, t5;
  uint128_t t7, t14, t16, t17;
  uint8_t t67, t108;

  // b0 @0x20dc
  var_588 = 0x0;
  var_158 = 0x0;
  // b1 @0x21cc
  // b2 @0x233c
  var_598 = arg2;
  t7 = (*(uint128_t*)(arg3));
  _cse1 = (rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7);
  _cse0 = (_cse1 * 0x77a0f8664ddccf40);
  t8 = (*(uint64_t*)((_cse0 + 0x79618ddc80f88690)));
  t9 = (*(uint64_t*)((_cse0 + 0x79618ddc80f88698)));
  t10 = (*(uint64_t*)((_cse0 + 0x79618ddc80f886a8)));
  t11 = (*(uint64_t*)((_cse0 + 0x79618ddc80f886b0)));
  t12 = (*(uint64_t*)((_cse0 + 0x79618ddc80f886b8)));
  t13 = (*(uint64_t*)((_cse0 + 0x79618ddc80f886c0)));
  (*(uint64_t*)(&var_158)) = (*(uint64_t*)(((uint8_t*)(arg3) + 0x10)));
  t14 = (*(uint128_t*)(((uint8_t*)(arg3) + 0x18)));
  t15 = (*(uint64_t*)(((uint8_t*)(arg3) + 0x28)));
  _cse6 = ((_cse1 * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
  _cse5 = ((_cse6 ^ 0x9d9caf13bd185659) + 0x9e3779b97f4a7c15);
  _cse4 = ((_cse5 ^ (_cse5 >> 0x1e)) * 0xbf58476d1ce4e5b9);
  _cse3 = ((_cse4 ^ (_cse4 >> 0x1b)) * 0x94d049bb133111eb);
  _cse9 = ((_cse6 ^ 0x76041dc123ecbdc5) + 0x9e3779b97f4a7c15);
  _cse8 = ((_cse9 ^ (_cse9 >> 0x1e)) * 0xbf58476d1ce4e5b9);
  _cse7 = ((_cse8 ^ (_cse8 >> 0x1b)) * 0x94d049bb133111eb);
  _cse2 = ((t12 - (_cse3 ^ (_cse3 >> 0x1f))) ^ (_cse7 ^ (_cse7 >> 0x1f)));
  _cse14 = ((_cse6 ^ 0xc4df2eab994e0705) + 0x9e3779b97f4a7c15);
  _cse13 = ((_cse14 ^ (_cse14 >> 0x1e)) * 0xbf58476d1ce4e5b9);
  _cse12 = (_cse13 ^ (_cse13 >> 0x1b));
  _cse11 = (((uint64_t)(((((uint32_t)(_cse12)) * 0x133111eb) ^ ((uint32_t)(((_cse12 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
  _cse10 = ((_cse11 != 0x0) ? _cse11 : 0x1);
  var_5c0 = ((_cse2 << (((uint64_t)((-(((uint32_t)(_cse10)))))) & 0x3f)) | (_cse2 >> _cse10));
  t16 = (*(uint128_t*)(((uint8_t*)(arg3) + 0x30)));
  t17 = (*(uint128_t*)(((uint8_t*)(arg3) + 0x40)));
  t18 = (*(uint64_t*)(((uint8_t*)(arg3) + 0x50)));
  t19 = (*(uint64_t*)(((uint8_t*)(arg3) + 0x58)));
  t20 = (*(uint64_t*)(((uint8_t*)(arg3) + 0x60)));
  t21 = (*(uint64_t*)(((uint8_t*)(arg3) + 0x68)));
  t22 = (*(uint64_t*)(((uint8_t*)(arg3) + 0x70)));
  t23 = (*(uint64_t*)(((uint8_t*)(arg3) + 0x78)));
  _cse19 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
  _cse18 = ((_cse19 ^ 0x805987dc19761b3) + 0x9e3779b97f4a7c15);
  _cse17 = ((_cse18 ^ (_cse18 >> 0x1e)) * 0xbf58476d1ce4e5b9);
  _cse16 = (_cse17 ^ (_cse17 >> 0x1b));
  _cse15 = (((uint64_t)(((((uint32_t)(_cse16)) * 0x133111eb) ^ ((uint32_t)(((_cse16 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
  if ((_cse15 != 0x0)) {
    t0 = _cse15;
  } else {
    t0 = 0x1;
  }
  _cse21 = ((_cse19 ^ 0x76041dc123ecbdc5) + 0x9e3779b97f4a7c15);
  _cse20 = ((_cse21 ^ (_cse21 >> 0x1e)) * 0xbf58476d1ce4e5b9);
  t1 = ((_cse20 ^ (_cse20 >> 0x1b)) * 0x94d049bb133111eb);
  _cse23 = ((_cse19 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
  _cse22 = ((_cse23 ^ (_cse23 >> 0x1e)) * 0xbf58476d1ce4e5b9);
  t2 = (((_cse22 ^ (_cse22 >> 0x1b)) * 0x94d049bb133111eb) >> 0x1f);
  _cse25 = ((_cse19 ^ 0x9d9caf13bd185659) + 0x9e3779b97f4a7c15);
  _cse24 = ((_cse25 ^ (_cse25 >> 0x1e)) * 0xbf58476d1ce4e5b9);
  t3 = (_cse24 ^ (_cse24 >> 0x1b));
  t4 = arg2;
  t5 = (__entry_sp - 0x680);
  while (true) {
    // b3 @0x27a4
    var_590 = var_588;
    // b4 @0x27b4
    _cse30 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
    _cse29 = ((_cse30 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
    _cse28 = ((_cse29 ^ (_cse29 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse27 = ((_cse28 ^ (_cse28 >> 0x1b)) * 0x94d049bb133111eb);
    _cse33 = ((_cse30 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
    _cse32 = ((_cse33 ^ (_cse33 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse31 = ((_cse32 ^ (_cse32 >> 0x1b)) * 0x94d049bb133111eb);
    _cse26 = ((t8 - (_cse27 ^ (_cse27 >> 0x1f))) ^ (_cse31 ^ (_cse31 >> 0x1f)));
    _cse38 = ((_cse30 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
    _cse37 = ((_cse38 ^ (_cse38 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse36 = (_cse37 ^ (_cse37 >> 0x1b));
    _cse35 = (((uint64_t)(((((uint32_t)(_cse36)) * 0x133111eb) ^ ((uint32_t)(((_cse36 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
    _cse34 = ((_cse35 != 0x0) ? _cse35 : 0x1);
    _cse42 = ((_cse30 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
    _cse41 = ((_cse42 ^ (_cse42 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse40 = ((_cse41 ^ (_cse41 >> 0x1b)) * 0x94d049bb133111eb);
    _cse45 = ((_cse30 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
    _cse44 = ((_cse45 ^ (_cse45 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse43 = ((_cse44 ^ (_cse44 >> 0x1b)) * 0x94d049bb133111eb);
    _cse39 = ((t9 - (_cse40 ^ (_cse40 >> 0x1f))) ^ (_cse43 ^ (_cse43 >> 0x1f)));
    _cse50 = ((_cse30 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
    _cse49 = ((_cse50 ^ (_cse50 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse48 = (_cse49 ^ (_cse49 >> 0x1b));
    _cse47 = (((uint64_t)(((((uint32_t)(_cse48)) * 0x133111eb) ^ ((uint32_t)(((_cse48 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
    _cse46 = ((_cse47 != 0x0) ? _cse47 : 0x1);
    _cse54 = ((_cse30 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
    _cse53 = ((_cse54 ^ (_cse54 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse52 = ((_cse53 ^ (_cse53 >> 0x1b)) * 0x94d049bb133111eb);
    _cse57 = ((_cse30 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
    _cse56 = ((_cse57 ^ (_cse57 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse55 = ((_cse56 ^ (_cse56 >> 0x1b)) * 0x94d049bb133111eb);
    _cse51 = ((t11 - (_cse52 ^ (_cse52 >> 0x1f))) ^ (_cse55 ^ (_cse55 >> 0x1f)));
    _cse62 = ((_cse30 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
    _cse61 = ((_cse62 ^ (_cse62 >> 0x1e)) * 0xbf58476d1ce4e5b9);
    _cse60 = (_cse61 ^ (_cse61 >> 0x1b));
    _cse59 = (((uint64_t)(((((uint32_t)(_cse60)) * 0x133111eb) ^ ((uint32_t)(((_cse60 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
    _cse58 = ((_cse59 != 0x0) ? _cse59 : 0x1);
    t24 = sub_1e98((((_cse26 << (((uint64_t)((-(((uint32_t)(_cse34)))))) & 0x3f)) | (_cse26 >> _cse34)) + 0x1840), ((_cse39 << (((uint64_t)((-(((uint32_t)(_cse46)))))) & 0x3f)) | (_cse39 >> _cse46)), ((_cse51 << (((uint64_t)((-(((uint32_t)(_cse58)))))) & 0x3f)) | (_cse51 >> _cse58)), &var_590, t0, t1, t2, t3);
    // b5 @0x27d4
    switch (t24) {
      case 0x0: /* handler @0x2914 */
        // b6 @0x2914
        var_588 = (var_588 + 0x4);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0x1: /* handler @0x2924 */
        // b7 @0x2924
        var_588 = (var_588 + 0x4);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0x2: /* handler @0x2934 */
        // b8 @0x2934
        var_588 = (var_588 + 0x4);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0x3: /* handler @0x29e4 */
        // b9 @0x29e4
        var_588 = (var_588 + 0x4);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0x4: /* handler @0x29f4 */
        // b10 @0x29f4
        var_588 = (var_588 + 0x4);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0x5: /* handler @0x2a04 */
        // b11 @0x2a04
        _cse69 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse68 = ((_cse69 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse67 = ((_cse68 ^ (_cse68 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse66 = ((_cse67 ^ (_cse67 >> 0x1b)) * 0x94d049bb133111eb);
        _cse72 = ((_cse69 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse71 = ((_cse72 ^ (_cse72 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse70 = ((_cse71 ^ (_cse71 >> 0x1b)) * 0x94d049bb133111eb);
        _cse65 = ((t8 - (_cse66 ^ (_cse66 >> 0x1f))) ^ (_cse70 ^ (_cse70 >> 0x1f)));
        _cse77 = ((_cse69 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse76 = ((_cse77 ^ (_cse77 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse75 = (_cse76 ^ (_cse76 >> 0x1b));
        _cse74 = (((uint64_t)(((((uint32_t)(_cse75)) * 0x133111eb) ^ ((uint32_t)(((_cse75 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse73 = ((_cse74 != 0x0) ? _cse74 : 0x1);
        _cse64 = ((_cse65 << (((uint64_t)((-(((uint32_t)(_cse73)))))) & 0x3f)) | (_cse65 >> _cse73));
        _cse63 = (_cse64 + 0x1840);
        _cse83 = ((_cse69 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse82 = ((_cse83 ^ (_cse83 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse81 = ((_cse82 ^ (_cse82 >> 0x1b)) * 0x94d049bb133111eb);
        _cse86 = ((_cse69 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse85 = ((_cse86 ^ (_cse86 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse84 = ((_cse85 ^ (_cse85 >> 0x1b)) * 0x94d049bb133111eb);
        _cse80 = ((t9 - (_cse81 ^ (_cse81 >> 0x1f))) ^ (_cse84 ^ (_cse84 >> 0x1f)));
        _cse91 = ((_cse69 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse90 = ((_cse91 ^ (_cse91 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse89 = (_cse90 ^ (_cse90 >> 0x1b));
        _cse88 = (((uint64_t)(((((uint32_t)(_cse89)) * 0x133111eb) ^ ((uint32_t)(((_cse89 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse87 = ((_cse88 != 0x0) ? _cse88 : 0x1);
        _cse79 = (_cse80 << (((uint64_t)((-(((uint32_t)(_cse87)))))) & 0x3f));
        _cse92 = (_cse80 >> _cse87);
        _cse78 = (_cse79 | _cse92);
        _cse98 = ((_cse69 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse97 = ((_cse98 ^ (_cse98 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse96 = ((_cse97 ^ (_cse97 >> 0x1b)) * 0x94d049bb133111eb);
        _cse101 = ((_cse69 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse100 = ((_cse101 ^ (_cse101 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse99 = ((_cse100 ^ (_cse100 >> 0x1b)) * 0x94d049bb133111eb);
        _cse95 = ((t11 - (_cse96 ^ (_cse96 >> 0x1f))) ^ (_cse99 ^ (_cse99 >> 0x1f)));
        _cse106 = ((_cse69 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse105 = ((_cse106 ^ (_cse106 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse104 = (_cse105 ^ (_cse105 >> 0x1b));
        _cse103 = (((uint64_t)(((((uint32_t)(_cse104)) * 0x133111eb) ^ ((uint32_t)(((_cse104 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse102 = ((_cse103 != 0x0) ? _cse103 : 0x1);
        _cse94 = (_cse95 << (((uint64_t)((-(((uint32_t)(_cse102)))))) & 0x3f));
        _cse107 = (_cse95 >> _cse102);
        _cse93 = (_cse94 | _cse107);
        t25 = sub_1f3c(_cse63, _cse78, _cse93, &var_590);
        t26 = sub_1f3c(_cse63, _cse78, _cse93, &var_590);
        t27 = sub_1f3c(_cse63, _cse78, _cse93, &var_590);
        t28 = var_588;
        (*(uint64_t*)(((uint64_t)(&var_168) + (t25 << 0x3)))) = ((uint64_t)(t5) - ((t26 + 0xf) & 0xfffffffffffffff0));
        var_588 = (t28 + 0x20);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t5 = ((uint64_t)(t5) - ((t26 + 0xf) & 0xfffffffffffffff0));
        continue;
      case 0x6: /* handler @0x2c28 */
        // b12 @0x2c28
        _cse114 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse113 = ((_cse114 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse112 = ((_cse113 ^ (_cse113 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse111 = ((_cse112 ^ (_cse112 >> 0x1b)) * 0x94d049bb133111eb);
        _cse117 = ((_cse114 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse116 = ((_cse117 ^ (_cse117 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse115 = ((_cse116 ^ (_cse116 >> 0x1b)) * 0x94d049bb133111eb);
        _cse110 = ((t8 - (_cse111 ^ (_cse111 >> 0x1f))) ^ (_cse115 ^ (_cse115 >> 0x1f)));
        _cse122 = ((_cse114 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse121 = ((_cse122 ^ (_cse122 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse120 = (_cse121 ^ (_cse121 >> 0x1b));
        _cse119 = (((uint64_t)(((((uint32_t)(_cse120)) * 0x133111eb) ^ ((uint32_t)(((_cse120 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse118 = ((_cse119 != 0x0) ? _cse119 : 0x1);
        _cse109 = ((_cse110 << (((uint64_t)((-(((uint32_t)(_cse118)))))) & 0x3f)) | (_cse110 >> _cse118));
        _cse108 = (_cse109 + 0x1840);
        _cse128 = ((_cse114 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse127 = ((_cse128 ^ (_cse128 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse126 = ((_cse127 ^ (_cse127 >> 0x1b)) * 0x94d049bb133111eb);
        _cse131 = ((_cse114 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse130 = ((_cse131 ^ (_cse131 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse129 = ((_cse130 ^ (_cse130 >> 0x1b)) * 0x94d049bb133111eb);
        _cse125 = ((t9 - (_cse126 ^ (_cse126 >> 0x1f))) ^ (_cse129 ^ (_cse129 >> 0x1f)));
        _cse136 = ((_cse114 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse135 = ((_cse136 ^ (_cse136 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse134 = (_cse135 ^ (_cse135 >> 0x1b));
        _cse133 = (((uint64_t)(((((uint32_t)(_cse134)) * 0x133111eb) ^ ((uint32_t)(((_cse134 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse132 = ((_cse133 != 0x0) ? _cse133 : 0x1);
        _cse124 = (_cse125 << (((uint64_t)((-(((uint32_t)(_cse132)))))) & 0x3f));
        _cse137 = (_cse125 >> _cse132);
        _cse123 = (_cse124 | _cse137);
        _cse143 = ((_cse114 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse142 = ((_cse143 ^ (_cse143 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse141 = ((_cse142 ^ (_cse142 >> 0x1b)) * 0x94d049bb133111eb);
        _cse146 = ((_cse114 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse145 = ((_cse146 ^ (_cse146 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse144 = ((_cse145 ^ (_cse145 >> 0x1b)) * 0x94d049bb133111eb);
        _cse140 = ((t11 - (_cse141 ^ (_cse141 >> 0x1f))) ^ (_cse144 ^ (_cse144 >> 0x1f)));
        _cse151 = ((_cse114 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse150 = ((_cse151 ^ (_cse151 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse149 = (_cse150 ^ (_cse150 >> 0x1b));
        _cse148 = (((uint64_t)(((((uint32_t)(_cse149)) * 0x133111eb) ^ ((uint32_t)(((_cse149 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse147 = ((_cse148 != 0x0) ? _cse148 : 0x1);
        _cse139 = (_cse140 << (((uint64_t)((-(((uint32_t)(_cse147)))))) & 0x3f));
        _cse152 = (_cse140 >> _cse147);
        _cse138 = (_cse139 | _cse152);
        t29 = sub_1f3c(_cse108, _cse123, _cse138, &var_590);
        t30 = sub_1f3c(_cse108, _cse123, _cse138, &var_590);
        t31 = sub_1f3c(_cse108, _cse123, _cse138, &var_590);
        t32 = sub_1f3c(_cse108, _cse123, _cse138, &var_590);
        t33 = (*(uint64_t*)(((uint64_t)(&var_168) + (t30 << 0x3))));
        t34 = (*(uint64_t*)(((uint64_t)(&var_168) + (t31 << 0x3))));
        t35 = var_598;
        var_588 = (var_588 + 0x10);
        (*(uint64_t*)(((uint64_t)(&var_168) + (t29 << 0x3)))) = ((t33 + t34) & ((t32 != 0x40) ? ((0x1 << (t32 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t4 = t35;
        continue;
      case 0x7: /* handler @0x2d60 */
        // b13 @0x2d60
        _cse159 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse158 = ((_cse159 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse157 = ((_cse158 ^ (_cse158 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse156 = ((_cse157 ^ (_cse157 >> 0x1b)) * 0x94d049bb133111eb);
        _cse162 = ((_cse159 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse161 = ((_cse162 ^ (_cse162 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse160 = ((_cse161 ^ (_cse161 >> 0x1b)) * 0x94d049bb133111eb);
        _cse155 = ((t8 - (_cse156 ^ (_cse156 >> 0x1f))) ^ (_cse160 ^ (_cse160 >> 0x1f)));
        _cse167 = ((_cse159 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse166 = ((_cse167 ^ (_cse167 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse165 = (_cse166 ^ (_cse166 >> 0x1b));
        _cse164 = (((uint64_t)(((((uint32_t)(_cse165)) * 0x133111eb) ^ ((uint32_t)(((_cse165 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse163 = ((_cse164 != 0x0) ? _cse164 : 0x1);
        _cse154 = ((_cse155 << (((uint64_t)((-(((uint32_t)(_cse163)))))) & 0x3f)) | (_cse155 >> _cse163));
        _cse153 = (_cse154 + 0x1840);
        _cse173 = ((_cse159 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse172 = ((_cse173 ^ (_cse173 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse171 = ((_cse172 ^ (_cse172 >> 0x1b)) * 0x94d049bb133111eb);
        _cse176 = ((_cse159 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse175 = ((_cse176 ^ (_cse176 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse174 = ((_cse175 ^ (_cse175 >> 0x1b)) * 0x94d049bb133111eb);
        _cse170 = ((t9 - (_cse171 ^ (_cse171 >> 0x1f))) ^ (_cse174 ^ (_cse174 >> 0x1f)));
        _cse181 = ((_cse159 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse180 = ((_cse181 ^ (_cse181 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse179 = (_cse180 ^ (_cse180 >> 0x1b));
        _cse178 = (((uint64_t)(((((uint32_t)(_cse179)) * 0x133111eb) ^ ((uint32_t)(((_cse179 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse177 = ((_cse178 != 0x0) ? _cse178 : 0x1);
        _cse169 = (_cse170 << (((uint64_t)((-(((uint32_t)(_cse177)))))) & 0x3f));
        _cse182 = (_cse170 >> _cse177);
        _cse168 = (_cse169 | _cse182);
        _cse188 = ((_cse159 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse187 = ((_cse188 ^ (_cse188 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse186 = ((_cse187 ^ (_cse187 >> 0x1b)) * 0x94d049bb133111eb);
        _cse191 = ((_cse159 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse190 = ((_cse191 ^ (_cse191 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse189 = ((_cse190 ^ (_cse190 >> 0x1b)) * 0x94d049bb133111eb);
        _cse185 = ((t11 - (_cse186 ^ (_cse186 >> 0x1f))) ^ (_cse189 ^ (_cse189 >> 0x1f)));
        _cse196 = ((_cse159 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse195 = ((_cse196 ^ (_cse196 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse194 = (_cse195 ^ (_cse195 >> 0x1b));
        _cse193 = (((uint64_t)(((((uint32_t)(_cse194)) * 0x133111eb) ^ ((uint32_t)(((_cse194 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse192 = ((_cse193 != 0x0) ? _cse193 : 0x1);
        _cse184 = (_cse185 << (((uint64_t)((-(((uint32_t)(_cse192)))))) & 0x3f));
        _cse197 = (_cse185 >> _cse192);
        _cse183 = (_cse184 | _cse197);
        t36 = sub_1f3c(_cse153, _cse168, _cse183, &var_590);
        t37 = sub_1f3c(_cse153, _cse168, _cse183, &var_590);
        t38 = sub_1f3c(_cse153, _cse168, _cse183, &var_590);
        t39 = sub_1f3c(_cse153, _cse168, _cse183, &var_590);
        t40 = (*(uint64_t*)(((uint64_t)(&var_168) + (t37 << 0x3))));
        t41 = (*(uint64_t*)(((uint64_t)(&var_168) + (t38 << 0x3))));
        t42 = var_598;
        var_588 = (var_588 + 0x10);
        (*(uint64_t*)(((uint64_t)(&var_168) + (t36 << 0x3)))) = ((t40 + t41) & ((t39 != 0x40) ? ((0x1 << (t39 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t4 = t42;
        continue;
      case 0x8: /* handler @0x2dfc */
        // b14 @0x2dfc
        _cse204 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse203 = ((_cse204 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse202 = ((_cse203 ^ (_cse203 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse201 = ((_cse202 ^ (_cse202 >> 0x1b)) * 0x94d049bb133111eb);
        _cse207 = ((_cse204 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse206 = ((_cse207 ^ (_cse207 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse205 = ((_cse206 ^ (_cse206 >> 0x1b)) * 0x94d049bb133111eb);
        _cse200 = ((t8 - (_cse201 ^ (_cse201 >> 0x1f))) ^ (_cse205 ^ (_cse205 >> 0x1f)));
        _cse212 = ((_cse204 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse211 = ((_cse212 ^ (_cse212 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse210 = (_cse211 ^ (_cse211 >> 0x1b));
        _cse209 = (((uint64_t)(((((uint32_t)(_cse210)) * 0x133111eb) ^ ((uint32_t)(((_cse210 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse208 = ((_cse209 != 0x0) ? _cse209 : 0x1);
        _cse199 = ((_cse200 << (((uint64_t)((-(((uint32_t)(_cse208)))))) & 0x3f)) | (_cse200 >> _cse208));
        _cse198 = (_cse199 + 0x1840);
        _cse218 = ((_cse204 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse217 = ((_cse218 ^ (_cse218 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse216 = ((_cse217 ^ (_cse217 >> 0x1b)) * 0x94d049bb133111eb);
        _cse221 = ((_cse204 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse220 = ((_cse221 ^ (_cse221 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse219 = ((_cse220 ^ (_cse220 >> 0x1b)) * 0x94d049bb133111eb);
        _cse215 = ((t9 - (_cse216 ^ (_cse216 >> 0x1f))) ^ (_cse219 ^ (_cse219 >> 0x1f)));
        _cse226 = ((_cse204 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse225 = ((_cse226 ^ (_cse226 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse224 = (_cse225 ^ (_cse225 >> 0x1b));
        _cse223 = (((uint64_t)(((((uint32_t)(_cse224)) * 0x133111eb) ^ ((uint32_t)(((_cse224 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse222 = ((_cse223 != 0x0) ? _cse223 : 0x1);
        _cse214 = (_cse215 << (((uint64_t)((-(((uint32_t)(_cse222)))))) & 0x3f));
        _cse227 = (_cse215 >> _cse222);
        _cse213 = (_cse214 | _cse227);
        _cse233 = ((_cse204 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse232 = ((_cse233 ^ (_cse233 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse231 = ((_cse232 ^ (_cse232 >> 0x1b)) * 0x94d049bb133111eb);
        _cse236 = ((_cse204 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse235 = ((_cse236 ^ (_cse236 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse234 = ((_cse235 ^ (_cse235 >> 0x1b)) * 0x94d049bb133111eb);
        _cse230 = ((t11 - (_cse231 ^ (_cse231 >> 0x1f))) ^ (_cse234 ^ (_cse234 >> 0x1f)));
        _cse241 = ((_cse204 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse240 = ((_cse241 ^ (_cse241 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse239 = (_cse240 ^ (_cse240 >> 0x1b));
        _cse238 = (((uint64_t)(((((uint32_t)(_cse239)) * 0x133111eb) ^ ((uint32_t)(((_cse239 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse237 = ((_cse238 != 0x0) ? _cse238 : 0x1);
        _cse229 = (_cse230 << (((uint64_t)((-(((uint32_t)(_cse237)))))) & 0x3f));
        _cse242 = (_cse230 >> _cse237);
        _cse228 = (_cse229 | _cse242);
        t43 = sub_1f3c(_cse198, _cse213, _cse228, &var_590);
        t44 = sub_1f3c(_cse198, _cse213, _cse228, &var_590);
        t45 = sub_1f3c(_cse198, _cse213, _cse228, &var_590);
        t46 = var_588;
        // b19 @0x2f98
        (*(uint64_t*)(((uint64_t)(&var_168) + (t43 << 0x3)))) = (t44 & ((t45 != 0x40) ? ((0x1 << (t45 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        var_588 = (t46 + 0x20);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0x9: /* handler @0x2e68 */
        // b15 @0x2e68
        _cse249 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse248 = ((_cse249 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse247 = ((_cse248 ^ (_cse248 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse246 = ((_cse247 ^ (_cse247 >> 0x1b)) * 0x94d049bb133111eb);
        _cse252 = ((_cse249 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse251 = ((_cse252 ^ (_cse252 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse250 = ((_cse251 ^ (_cse251 >> 0x1b)) * 0x94d049bb133111eb);
        _cse245 = ((t8 - (_cse246 ^ (_cse246 >> 0x1f))) ^ (_cse250 ^ (_cse250 >> 0x1f)));
        _cse257 = ((_cse249 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse256 = ((_cse257 ^ (_cse257 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse255 = (_cse256 ^ (_cse256 >> 0x1b));
        _cse254 = (((uint64_t)(((((uint32_t)(_cse255)) * 0x133111eb) ^ ((uint32_t)(((_cse255 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse253 = ((_cse254 != 0x0) ? _cse254 : 0x1);
        _cse244 = ((_cse245 << (((uint64_t)((-(((uint32_t)(_cse253)))))) & 0x3f)) | (_cse245 >> _cse253));
        _cse243 = (_cse244 + 0x1840);
        _cse263 = ((_cse249 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse262 = ((_cse263 ^ (_cse263 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse261 = ((_cse262 ^ (_cse262 >> 0x1b)) * 0x94d049bb133111eb);
        _cse266 = ((_cse249 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse265 = ((_cse266 ^ (_cse266 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse264 = ((_cse265 ^ (_cse265 >> 0x1b)) * 0x94d049bb133111eb);
        _cse260 = ((t9 - (_cse261 ^ (_cse261 >> 0x1f))) ^ (_cse264 ^ (_cse264 >> 0x1f)));
        _cse271 = ((_cse249 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse270 = ((_cse271 ^ (_cse271 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse269 = (_cse270 ^ (_cse270 >> 0x1b));
        _cse268 = (((uint64_t)(((((uint32_t)(_cse269)) * 0x133111eb) ^ ((uint32_t)(((_cse269 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse267 = ((_cse268 != 0x0) ? _cse268 : 0x1);
        _cse259 = (_cse260 << (((uint64_t)((-(((uint32_t)(_cse267)))))) & 0x3f));
        _cse272 = (_cse260 >> _cse267);
        _cse258 = (_cse259 | _cse272);
        _cse278 = ((_cse249 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse277 = ((_cse278 ^ (_cse278 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse276 = ((_cse277 ^ (_cse277 >> 0x1b)) * 0x94d049bb133111eb);
        _cse281 = ((_cse249 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse280 = ((_cse281 ^ (_cse281 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse279 = ((_cse280 ^ (_cse280 >> 0x1b)) * 0x94d049bb133111eb);
        _cse275 = ((t11 - (_cse276 ^ (_cse276 >> 0x1f))) ^ (_cse279 ^ (_cse279 >> 0x1f)));
        _cse286 = ((_cse249 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse285 = ((_cse286 ^ (_cse286 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse284 = (_cse285 ^ (_cse285 >> 0x1b));
        _cse283 = (((uint64_t)(((((uint32_t)(_cse284)) * 0x133111eb) ^ ((uint32_t)(((_cse284 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse282 = ((_cse283 != 0x0) ? _cse283 : 0x1);
        _cse274 = (_cse275 << (((uint64_t)((-(((uint32_t)(_cse282)))))) & 0x3f));
        _cse287 = (_cse275 >> _cse282);
        _cse273 = (_cse274 | _cse287);
        t47 = sub_1f3c(_cse243, _cse258, _cse273, &var_590);
        t48 = sub_1f3c(_cse243, _cse258, _cse273, &var_590);
        t49 = sub_1f3c(_cse243, _cse258, _cse273, &var_590);
        t50 = (*(uint64_t*)(((uint64_t)(&var_168) + (t47 << 0x3))));
        t51 = (*(uint64_t*)(((uint64_t)(&var_168) + (t48 << 0x3))));
        t6 = 0x0;
        // b16 @0x2ecc
        (*(uint64_t*)(((uint64_t)(t5) - 0x10))) = t6;
        if ((((t49 + 0x7) >> 0x3) > t6)) {
L_0x2ed8:
          // b17 @0x2ed8
          (*(uint8_t*)((t51 + t6))) = ((uint8_t)((t50 >> ((t6 << 0x3) & 0x3f))));
          t6 = (t6 + 0x1);
          // b16 @0x2ecc
          (*(uint64_t*)(((uint64_t)(t5) - 0x10))) = t6;
          if ((((t49 + 0x7) >> 0x3) > t6)) {
            goto L_0x2ed8;
          }
        }
        // b18 @0x2eec
        var_588 = (var_588 + 0x20);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t5 = ((uint64_t)(t5) - 0x10);
        continue;
      case 0xa: /* handler @0x2fa4 */
        // b20 @0x2fa4
        _cse294 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse293 = ((_cse294 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse292 = ((_cse293 ^ (_cse293 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse291 = ((_cse292 ^ (_cse292 >> 0x1b)) * 0x94d049bb133111eb);
        _cse297 = ((_cse294 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse296 = ((_cse297 ^ (_cse297 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse295 = ((_cse296 ^ (_cse296 >> 0x1b)) * 0x94d049bb133111eb);
        _cse290 = ((t8 - (_cse291 ^ (_cse291 >> 0x1f))) ^ (_cse295 ^ (_cse295 >> 0x1f)));
        _cse302 = ((_cse294 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse301 = ((_cse302 ^ (_cse302 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse300 = (_cse301 ^ (_cse301 >> 0x1b));
        _cse299 = (((uint64_t)(((((uint32_t)(_cse300)) * 0x133111eb) ^ ((uint32_t)(((_cse300 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse298 = ((_cse299 != 0x0) ? _cse299 : 0x1);
        _cse289 = ((_cse290 << (((uint64_t)((-(((uint32_t)(_cse298)))))) & 0x3f)) | (_cse290 >> _cse298));
        _cse288 = (_cse289 + 0x1840);
        _cse308 = ((_cse294 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse307 = ((_cse308 ^ (_cse308 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse306 = ((_cse307 ^ (_cse307 >> 0x1b)) * 0x94d049bb133111eb);
        _cse311 = ((_cse294 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse310 = ((_cse311 ^ (_cse311 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse309 = ((_cse310 ^ (_cse310 >> 0x1b)) * 0x94d049bb133111eb);
        _cse305 = ((t9 - (_cse306 ^ (_cse306 >> 0x1f))) ^ (_cse309 ^ (_cse309 >> 0x1f)));
        _cse316 = ((_cse294 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse315 = ((_cse316 ^ (_cse316 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse314 = (_cse315 ^ (_cse315 >> 0x1b));
        _cse313 = (((uint64_t)(((((uint32_t)(_cse314)) * 0x133111eb) ^ ((uint32_t)(((_cse314 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse312 = ((_cse313 != 0x0) ? _cse313 : 0x1);
        _cse304 = (_cse305 << (((uint64_t)((-(((uint32_t)(_cse312)))))) & 0x3f));
        _cse317 = (_cse305 >> _cse312);
        _cse303 = (_cse304 | _cse317);
        _cse323 = ((_cse294 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse322 = ((_cse323 ^ (_cse323 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse321 = ((_cse322 ^ (_cse322 >> 0x1b)) * 0x94d049bb133111eb);
        _cse326 = ((_cse294 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse325 = ((_cse326 ^ (_cse326 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse324 = ((_cse325 ^ (_cse325 >> 0x1b)) * 0x94d049bb133111eb);
        _cse320 = ((t11 - (_cse321 ^ (_cse321 >> 0x1f))) ^ (_cse324 ^ (_cse324 >> 0x1f)));
        _cse331 = ((_cse294 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse330 = ((_cse331 ^ (_cse331 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse329 = (_cse330 ^ (_cse330 >> 0x1b));
        _cse328 = (((uint64_t)(((((uint32_t)(_cse329)) * 0x133111eb) ^ ((uint32_t)(((_cse329 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse327 = ((_cse328 != 0x0) ? _cse328 : 0x1);
        _cse319 = (_cse320 << (((uint64_t)((-(((uint32_t)(_cse327)))))) & 0x3f));
        _cse332 = (_cse320 >> _cse327);
        _cse318 = (_cse319 | _cse332);
        t52 = sub_1f3c(_cse288, _cse303, _cse318, &var_590);
        t53 = sub_1f3c(_cse288, _cse303, _cse318, &var_590);
        t54 = sub_1f3c(_cse288, _cse303, _cse318, &var_590);
        var_588 = (var_588 + 0x20);
        (*(uint64_t*)(((uint64_t)(&var_168) + (t52 << 0x3)))) = (t53 & ((t54 != 0x40) ? ((0x1 << (t54 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0xb: /* handler @0x3018 */
        // b21 @0x3018
        _cse339 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse338 = ((_cse339 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse337 = ((_cse338 ^ (_cse338 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse336 = ((_cse337 ^ (_cse337 >> 0x1b)) * 0x94d049bb133111eb);
        _cse342 = ((_cse339 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse341 = ((_cse342 ^ (_cse342 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse340 = ((_cse341 ^ (_cse341 >> 0x1b)) * 0x94d049bb133111eb);
        _cse335 = ((t8 - (_cse336 ^ (_cse336 >> 0x1f))) ^ (_cse340 ^ (_cse340 >> 0x1f)));
        _cse347 = ((_cse339 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse346 = ((_cse347 ^ (_cse347 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse345 = (_cse346 ^ (_cse346 >> 0x1b));
        _cse344 = (((uint64_t)(((((uint32_t)(_cse345)) * 0x133111eb) ^ ((uint32_t)(((_cse345 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse343 = ((_cse344 != 0x0) ? _cse344 : 0x1);
        _cse334 = ((_cse335 << (((uint64_t)((-(((uint32_t)(_cse343)))))) & 0x3f)) | (_cse335 >> _cse343));
        _cse333 = (_cse334 + 0x1840);
        _cse353 = ((_cse339 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse352 = ((_cse353 ^ (_cse353 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse351 = ((_cse352 ^ (_cse352 >> 0x1b)) * 0x94d049bb133111eb);
        _cse356 = ((_cse339 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse355 = ((_cse356 ^ (_cse356 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse354 = ((_cse355 ^ (_cse355 >> 0x1b)) * 0x94d049bb133111eb);
        _cse350 = ((t9 - (_cse351 ^ (_cse351 >> 0x1f))) ^ (_cse354 ^ (_cse354 >> 0x1f)));
        _cse361 = ((_cse339 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse360 = ((_cse361 ^ (_cse361 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse359 = (_cse360 ^ (_cse360 >> 0x1b));
        _cse358 = (((uint64_t)(((((uint32_t)(_cse359)) * 0x133111eb) ^ ((uint32_t)(((_cse359 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse357 = ((_cse358 != 0x0) ? _cse358 : 0x1);
        _cse349 = (_cse350 << (((uint64_t)((-(((uint32_t)(_cse357)))))) & 0x3f));
        _cse362 = (_cse350 >> _cse357);
        _cse348 = (_cse349 | _cse362);
        _cse368 = ((_cse339 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse367 = ((_cse368 ^ (_cse368 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse366 = ((_cse367 ^ (_cse367 >> 0x1b)) * 0x94d049bb133111eb);
        _cse371 = ((_cse339 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse370 = ((_cse371 ^ (_cse371 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse369 = ((_cse370 ^ (_cse370 >> 0x1b)) * 0x94d049bb133111eb);
        _cse365 = ((t11 - (_cse366 ^ (_cse366 >> 0x1f))) ^ (_cse369 ^ (_cse369 >> 0x1f)));
        _cse376 = ((_cse339 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse375 = ((_cse376 ^ (_cse376 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse374 = (_cse375 ^ (_cse375 >> 0x1b));
        _cse373 = (((uint64_t)(((((uint32_t)(_cse374)) * 0x133111eb) ^ ((uint32_t)(((_cse374 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse372 = ((_cse373 != 0x0) ? _cse373 : 0x1);
        _cse364 = (_cse365 << (((uint64_t)((-(((uint32_t)(_cse372)))))) & 0x3f));
        _cse377 = (_cse365 >> _cse372);
        _cse363 = (_cse364 | _cse377);
        t55 = sub_1f3c(_cse333, _cse348, _cse363, &var_590);
        t56 = sub_1f3c(_cse333, _cse348, _cse363, &var_590);
        t57 = sub_1f3c(_cse333, _cse348, _cse363, &var_590);
        t58 = sub_1f3c(_cse333, _cse348, _cse363, &var_590);
        t59 = (*(uint64_t*)(((uint64_t)(&var_168) + (t56 << 0x3))));
        t60 = (*(uint64_t*)(((uint64_t)(&var_168) + (t57 << 0x3))));
        t61 = var_598;
        var_588 = (var_588 + 0x10);
        (*(uint64_t*)(((uint64_t)(&var_168) + (t55 << 0x3)))) = ((t59 + t60) & ((t58 != 0x40) ? ((0x1 << (t58 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t4 = t61;
        continue;
      case 0xc: /* handler @0x30b4 */
        // b22 @0x30b4
        _cse384 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse383 = ((_cse384 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse382 = ((_cse383 ^ (_cse383 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse381 = ((_cse382 ^ (_cse382 >> 0x1b)) * 0x94d049bb133111eb);
        _cse387 = ((_cse384 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse386 = ((_cse387 ^ (_cse387 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse385 = ((_cse386 ^ (_cse386 >> 0x1b)) * 0x94d049bb133111eb);
        _cse380 = ((t8 - (_cse381 ^ (_cse381 >> 0x1f))) ^ (_cse385 ^ (_cse385 >> 0x1f)));
        _cse392 = ((_cse384 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse391 = ((_cse392 ^ (_cse392 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse390 = (_cse391 ^ (_cse391 >> 0x1b));
        _cse389 = (((uint64_t)(((((uint32_t)(_cse390)) * 0x133111eb) ^ ((uint32_t)(((_cse390 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse388 = ((_cse389 != 0x0) ? _cse389 : 0x1);
        _cse379 = ((_cse380 << (((uint64_t)((-(((uint32_t)(_cse388)))))) & 0x3f)) | (_cse380 >> _cse388));
        _cse378 = (_cse379 + 0x1840);
        _cse398 = ((_cse384 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse397 = ((_cse398 ^ (_cse398 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse396 = ((_cse397 ^ (_cse397 >> 0x1b)) * 0x94d049bb133111eb);
        _cse401 = ((_cse384 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse400 = ((_cse401 ^ (_cse401 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse399 = ((_cse400 ^ (_cse400 >> 0x1b)) * 0x94d049bb133111eb);
        _cse395 = ((t9 - (_cse396 ^ (_cse396 >> 0x1f))) ^ (_cse399 ^ (_cse399 >> 0x1f)));
        _cse406 = ((_cse384 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse405 = ((_cse406 ^ (_cse406 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse404 = (_cse405 ^ (_cse405 >> 0x1b));
        _cse403 = (((uint64_t)(((((uint32_t)(_cse404)) * 0x133111eb) ^ ((uint32_t)(((_cse404 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse402 = ((_cse403 != 0x0) ? _cse403 : 0x1);
        _cse394 = (_cse395 << (((uint64_t)((-(((uint32_t)(_cse402)))))) & 0x3f));
        _cse407 = (_cse395 >> _cse402);
        _cse393 = (_cse394 | _cse407);
        _cse413 = ((_cse384 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse412 = ((_cse413 ^ (_cse413 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse411 = ((_cse412 ^ (_cse412 >> 0x1b)) * 0x94d049bb133111eb);
        _cse416 = ((_cse384 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse415 = ((_cse416 ^ (_cse416 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse414 = ((_cse415 ^ (_cse415 >> 0x1b)) * 0x94d049bb133111eb);
        _cse410 = ((t11 - (_cse411 ^ (_cse411 >> 0x1f))) ^ (_cse414 ^ (_cse414 >> 0x1f)));
        _cse421 = ((_cse384 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse420 = ((_cse421 ^ (_cse421 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse419 = (_cse420 ^ (_cse420 >> 0x1b));
        _cse418 = (((uint64_t)(((((uint32_t)(_cse419)) * 0x133111eb) ^ ((uint32_t)(((_cse419 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse417 = ((_cse418 != 0x0) ? _cse418 : 0x1);
        _cse409 = (_cse410 << (((uint64_t)((-(((uint32_t)(_cse417)))))) & 0x3f));
        _cse422 = (_cse410 >> _cse417);
        _cse408 = (_cse409 | _cse422);
        t62 = sub_1f3c(_cse378, _cse393, _cse408, &var_590);
        t63 = sub_1f3c(_cse378, _cse393, _cse408, &var_590);
        t64 = sub_1f3c(_cse378, _cse393, _cse408, &var_590);
        t65 = (*(uint64_t*)(((uint64_t)(&var_168) + (t63 << 0x3))));
        (*(uint64_t*)(((uint64_t)(t5) - 0x10))) = 0x0;
        (*(uint64_t*)(((uint64_t)(t5) - 0x20))) = 0x0;
        // b23 @0x3128
        t66 = (*(uint64_t*)(((uint64_t)(t5) - 0x10)));
        if ((((t64 + 0x7) >> 0x3) > t66)) {
L_0x3134:
          // b24 @0x3134
          t67 = (*(uint8_t*)((t65 + t66)));
          _cse423 = ((uint64_t)(t5) - 0x20);
          t68 = (*(uint64_t*)(_cse423));
          (*(uint64_t*)(((uint64_t)(t5) - 0x10))) = (t66 + 0x1);
          (*(uint64_t*)(_cse423)) = (t68 | (((uint64_t)(t67)) << ((t66 << 0x3) & 0x3f)));
          // b23 @0x3128
          t66 = (*(uint64_t*)(((uint64_t)(t5) - 0x10)));
          if ((((t64 + 0x7) >> 0x3) > t66)) {
            goto L_0x3134;
          }
        }
        // b25 @0x3158
        t69 = (*(uint64_t*)(((uint64_t)(t5) - 0x20)));
        var_588 = (var_588 + 0x20);
        (*(uint64_t*)(((uint64_t)(&var_168) + (t62 << 0x3)))) = (t69 & ((t64 != 0x40) ? ((0x1 << (t64 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t5 = ((uint64_t)(t5) - 0x20);
        continue;
      case 0xd: /* handler @0x318c */
        // b26 @0x318c
        _cse430 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse429 = ((_cse430 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse428 = ((_cse429 ^ (_cse429 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse427 = ((_cse428 ^ (_cse428 >> 0x1b)) * 0x94d049bb133111eb);
        _cse433 = ((_cse430 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse432 = ((_cse433 ^ (_cse433 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse431 = ((_cse432 ^ (_cse432 >> 0x1b)) * 0x94d049bb133111eb);
        _cse426 = ((t8 - (_cse427 ^ (_cse427 >> 0x1f))) ^ (_cse431 ^ (_cse431 >> 0x1f)));
        _cse438 = ((_cse430 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse437 = ((_cse438 ^ (_cse438 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse436 = (_cse437 ^ (_cse437 >> 0x1b));
        _cse435 = (((uint64_t)(((((uint32_t)(_cse436)) * 0x133111eb) ^ ((uint32_t)(((_cse436 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse434 = ((_cse435 != 0x0) ? _cse435 : 0x1);
        _cse425 = ((_cse426 << (((uint64_t)((-(((uint32_t)(_cse434)))))) & 0x3f)) | (_cse426 >> _cse434));
        _cse424 = (_cse425 + 0x1840);
        _cse444 = ((_cse430 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse443 = ((_cse444 ^ (_cse444 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse442 = ((_cse443 ^ (_cse443 >> 0x1b)) * 0x94d049bb133111eb);
        _cse447 = ((_cse430 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse446 = ((_cse447 ^ (_cse447 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse445 = ((_cse446 ^ (_cse446 >> 0x1b)) * 0x94d049bb133111eb);
        _cse441 = ((t9 - (_cse442 ^ (_cse442 >> 0x1f))) ^ (_cse445 ^ (_cse445 >> 0x1f)));
        _cse452 = ((_cse430 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse451 = ((_cse452 ^ (_cse452 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse450 = (_cse451 ^ (_cse451 >> 0x1b));
        _cse449 = (((uint64_t)(((((uint32_t)(_cse450)) * 0x133111eb) ^ ((uint32_t)(((_cse450 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse448 = ((_cse449 != 0x0) ? _cse449 : 0x1);
        _cse440 = (_cse441 << (((uint64_t)((-(((uint32_t)(_cse448)))))) & 0x3f));
        _cse453 = (_cse441 >> _cse448);
        _cse439 = (_cse440 | _cse453);
        _cse459 = ((_cse430 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse458 = ((_cse459 ^ (_cse459 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse457 = ((_cse458 ^ (_cse458 >> 0x1b)) * 0x94d049bb133111eb);
        _cse462 = ((_cse430 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse461 = ((_cse462 ^ (_cse462 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse460 = ((_cse461 ^ (_cse461 >> 0x1b)) * 0x94d049bb133111eb);
        _cse456 = ((t11 - (_cse457 ^ (_cse457 >> 0x1f))) ^ (_cse460 ^ (_cse460 >> 0x1f)));
        _cse467 = ((_cse430 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse466 = ((_cse467 ^ (_cse467 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse465 = (_cse466 ^ (_cse466 >> 0x1b));
        _cse464 = (((uint64_t)(((((uint32_t)(_cse465)) * 0x133111eb) ^ ((uint32_t)(((_cse465 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse463 = ((_cse464 != 0x0) ? _cse464 : 0x1);
        _cse455 = (_cse456 << (((uint64_t)((-(((uint32_t)(_cse463)))))) & 0x3f));
        _cse468 = (_cse456 >> _cse463);
        _cse454 = (_cse455 | _cse468);
        t70 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t71 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t72 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_5d0 = t72;
        t73 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_5d8 = t73;
        t74 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_5e0 = t74;
        t75 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_5e8 = t75;
        t76 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_5f0 = t76;
        t77 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_5f8 = t77;
        t78 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_600 = t78;
        t79 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_610 = t79;
        t80 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t81 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_640 = t81;
        t82 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        var_608 = t82;
        t83 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t84 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t85 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t86 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t87 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t88 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t89 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t90 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t91 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t92 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t93 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t94 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t95 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        t96 = sub_1f3c(_cse424, _cse439, _cse454, &var_590);
        // b27 @0x341c
        // b28 @0x3428
        // b29 @0x3434
        t97 = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))(*(uint64_t*)((((var_5c0 + t70) << 0x3) + 0x7998))))((*(uint64_t*)(((uint64_t)(&var_168) + (var_5d0 << 0x3)))), (*(uint64_t*)(((uint64_t)(&var_168) + (var_5d8 << 0x3)))), (*(uint64_t*)(((uint64_t)(&var_168) + (var_5e0 << 0x3)))), (*(uint64_t*)(((uint64_t)(&var_168) + (var_5e8 << 0x3)))), (*(uint64_t*)(((uint64_t)(&var_168) + (var_5f0 << 0x3)))), (*(uint64_t*)(((uint64_t)(&var_168) + (var_5f8 << 0x3)))), (*(uint64_t*)(((uint64_t)(&var_168) + (var_600 << 0x3)))), (*(uint64_t*)(((uint64_t)(&var_168) + (var_610 << 0x3)))));
        t98 = var_608;
        // b30 @0x3528
        (*(uint64_t*)(((uint64_t)(&var_168) + (var_640 << 0x3)))) = (t97 & ((t98 != 0x40) ? ((0x1 << (t98 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        // b31 @0x35d0
        t99 = var_598;
        var_588 = (var_588 + 0x40);
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t4 = t99;
        continue;
      case 0xe: /* handler @0x35e4 */
        // b32 @0x35e4
        _cse475 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse474 = ((_cse475 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse473 = ((_cse474 ^ (_cse474 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse472 = ((_cse473 ^ (_cse473 >> 0x1b)) * 0x94d049bb133111eb);
        _cse478 = ((_cse475 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse477 = ((_cse478 ^ (_cse478 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse476 = ((_cse477 ^ (_cse477 >> 0x1b)) * 0x94d049bb133111eb);
        _cse471 = ((t8 - (_cse472 ^ (_cse472 >> 0x1f))) ^ (_cse476 ^ (_cse476 >> 0x1f)));
        _cse483 = ((_cse475 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse482 = ((_cse483 ^ (_cse483 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse481 = (_cse482 ^ (_cse482 >> 0x1b));
        _cse480 = (((uint64_t)(((((uint32_t)(_cse481)) * 0x133111eb) ^ ((uint32_t)(((_cse481 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse479 = ((_cse480 != 0x0) ? _cse480 : 0x1);
        _cse470 = ((_cse471 << (((uint64_t)((-(((uint32_t)(_cse479)))))) & 0x3f)) | (_cse471 >> _cse479));
        _cse469 = (_cse470 + 0x1840);
        _cse489 = ((_cse475 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse488 = ((_cse489 ^ (_cse489 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse487 = ((_cse488 ^ (_cse488 >> 0x1b)) * 0x94d049bb133111eb);
        _cse492 = ((_cse475 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse491 = ((_cse492 ^ (_cse492 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse490 = ((_cse491 ^ (_cse491 >> 0x1b)) * 0x94d049bb133111eb);
        _cse486 = ((t9 - (_cse487 ^ (_cse487 >> 0x1f))) ^ (_cse490 ^ (_cse490 >> 0x1f)));
        _cse497 = ((_cse475 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse496 = ((_cse497 ^ (_cse497 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse495 = (_cse496 ^ (_cse496 >> 0x1b));
        _cse494 = (((uint64_t)(((((uint32_t)(_cse495)) * 0x133111eb) ^ ((uint32_t)(((_cse495 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse493 = ((_cse494 != 0x0) ? _cse494 : 0x1);
        _cse485 = (_cse486 << (((uint64_t)((-(((uint32_t)(_cse493)))))) & 0x3f));
        _cse498 = (_cse486 >> _cse493);
        _cse484 = (_cse485 | _cse498);
        _cse504 = ((_cse475 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse503 = ((_cse504 ^ (_cse504 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse502 = ((_cse503 ^ (_cse503 >> 0x1b)) * 0x94d049bb133111eb);
        _cse507 = ((_cse475 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse506 = ((_cse507 ^ (_cse507 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse505 = ((_cse506 ^ (_cse506 >> 0x1b)) * 0x94d049bb133111eb);
        _cse501 = ((t11 - (_cse502 ^ (_cse502 >> 0x1f))) ^ (_cse505 ^ (_cse505 >> 0x1f)));
        _cse512 = ((_cse475 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse511 = ((_cse512 ^ (_cse512 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse510 = (_cse511 ^ (_cse511 >> 0x1b));
        _cse509 = (((uint64_t)(((((uint32_t)(_cse510)) * 0x133111eb) ^ ((uint32_t)(((_cse510 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse508 = ((_cse509 != 0x0) ? _cse509 : 0x1);
        _cse500 = (_cse501 << (((uint64_t)((-(((uint32_t)(_cse508)))))) & 0x3f));
        _cse513 = (_cse501 >> _cse508);
        _cse499 = (_cse500 | _cse513);
        t100 = sub_1f3c(_cse469, _cse484, _cse499, &var_590);
        t101 = sub_1f3c(_cse469, _cse484, _cse499, &var_590);
        t102 = sub_1f3c(_cse469, _cse484, _cse499, &var_590);
        var_588 = (var_588 + 0x20);
        (*(uint64_t*)(((uint64_t)(&var_168) + (t100 << 0x3)))) = (t101 & ((t102 != 0x40) ? ((0x1 << (t102 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        continue;
      case 0xf: /* handler @0x3700 */
        // b33 @0x3700
        _cse520 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse519 = ((_cse520 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse518 = ((_cse519 ^ (_cse519 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse517 = ((_cse518 ^ (_cse518 >> 0x1b)) * 0x94d049bb133111eb);
        _cse523 = ((_cse520 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse522 = ((_cse523 ^ (_cse523 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse521 = ((_cse522 ^ (_cse522 >> 0x1b)) * 0x94d049bb133111eb);
        _cse516 = ((t8 - (_cse517 ^ (_cse517 >> 0x1f))) ^ (_cse521 ^ (_cse521 >> 0x1f)));
        _cse528 = ((_cse520 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse527 = ((_cse528 ^ (_cse528 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse526 = (_cse527 ^ (_cse527 >> 0x1b));
        _cse525 = (((uint64_t)(((((uint32_t)(_cse526)) * 0x133111eb) ^ ((uint32_t)(((_cse526 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse524 = ((_cse525 != 0x0) ? _cse525 : 0x1);
        _cse515 = ((_cse516 << (((uint64_t)((-(((uint32_t)(_cse524)))))) & 0x3f)) | (_cse516 >> _cse524));
        _cse514 = (_cse515 + 0x1840);
        _cse534 = ((_cse520 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse533 = ((_cse534 ^ (_cse534 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse532 = ((_cse533 ^ (_cse533 >> 0x1b)) * 0x94d049bb133111eb);
        _cse537 = ((_cse520 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse536 = ((_cse537 ^ (_cse537 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse535 = ((_cse536 ^ (_cse536 >> 0x1b)) * 0x94d049bb133111eb);
        _cse531 = ((t9 - (_cse532 ^ (_cse532 >> 0x1f))) ^ (_cse535 ^ (_cse535 >> 0x1f)));
        _cse542 = ((_cse520 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse541 = ((_cse542 ^ (_cse542 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse540 = (_cse541 ^ (_cse541 >> 0x1b));
        _cse539 = (((uint64_t)(((((uint32_t)(_cse540)) * 0x133111eb) ^ ((uint32_t)(((_cse540 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse538 = ((_cse539 != 0x0) ? _cse539 : 0x1);
        _cse530 = (_cse531 << (((uint64_t)((-(((uint32_t)(_cse538)))))) & 0x3f));
        _cse543 = (_cse531 >> _cse538);
        _cse529 = (_cse530 | _cse543);
        _cse549 = ((_cse520 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse548 = ((_cse549 ^ (_cse549 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse547 = ((_cse548 ^ (_cse548 >> 0x1b)) * 0x94d049bb133111eb);
        _cse552 = ((_cse520 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse551 = ((_cse552 ^ (_cse552 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse550 = ((_cse551 ^ (_cse551 >> 0x1b)) * 0x94d049bb133111eb);
        _cse546 = ((t11 - (_cse547 ^ (_cse547 >> 0x1f))) ^ (_cse550 ^ (_cse550 >> 0x1f)));
        _cse557 = ((_cse520 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse556 = ((_cse557 ^ (_cse557 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse555 = (_cse556 ^ (_cse556 >> 0x1b));
        _cse554 = (((uint64_t)(((((uint32_t)(_cse555)) * 0x133111eb) ^ ((uint32_t)(((_cse555 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse553 = ((_cse554 != 0x0) ? _cse554 : 0x1);
        _cse545 = (_cse546 << (((uint64_t)((-(((uint32_t)(_cse553)))))) & 0x3f));
        _cse558 = (_cse546 >> _cse553);
        _cse544 = (_cse545 | _cse558);
        t103 = sub_1f3c(_cse514, _cse529, _cse544, &var_590);
        t104 = sub_1f3c(_cse514, _cse529, _cse544, &var_590);
        t105 = sub_1f3c(_cse514, _cse529, _cse544, &var_590);
        t106 = (*(uint64_t*)(((uint64_t)(&var_168) + (t104 << 0x3))));
        (*(uint64_t*)(((uint64_t)(t5) - 0x10))) = 0x0;
        (*(uint64_t*)(((uint64_t)(t5) - 0x20))) = 0x0;
        // b34 @0x3774
        t107 = (*(uint64_t*)(((uint64_t)(t5) - 0x10)));
        if ((((t105 + 0x7) >> 0x3) > t107)) {
L_0x3780:
          // b35 @0x3780
          t108 = (*(uint8_t*)((t106 + t107)));
          _cse559 = ((uint64_t)(t5) - 0x20);
          t109 = (*(uint64_t*)(_cse559));
          (*(uint64_t*)(((uint64_t)(t5) - 0x10))) = (t107 + 0x1);
          (*(uint64_t*)(_cse559)) = (t109 | (((uint64_t)(t108)) << ((t107 << 0x3) & 0x3f)));
          // b34 @0x3774
          t107 = (*(uint64_t*)(((uint64_t)(t5) - 0x10)));
          if ((((t105 + 0x7) >> 0x3) > t107)) {
            goto L_0x3780;
          }
        }
        // b36 @0x37a4
        t110 = (*(uint64_t*)(((uint64_t)(t5) - 0x20)));
        var_588 = (var_588 + 0x20);
        (*(uint64_t*)(((uint64_t)(&var_168) + (t103 << 0x3)))) = (t110 & ((t105 != 0x40) ? ((0x1 << (t105 & 0x3f)) - 0x1) : 0xffffffffffffffff));
        t0 = t1 = t2 = t3 = 0x0; /* t0, t1, t2, t3: never set up on this edge */
        t5 = ((uint64_t)(t5) - 0x20);
        continue;
      case 0x10: /* handler @0x37d8 */
        // b37 @0x37d8
        _cse564 = (((rotr64(arg1, 0x34) ^ 0x5e60efc8983300b7) * 0x190f650025ef7507) + 0x85b7e8684b0d91c4);
        _cse563 = ((_cse564 ^ 0xa1ac1d6a6190dd9a) + 0x9e3779b97f4a7c15);
        _cse562 = ((_cse563 ^ (_cse563 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse561 = ((_cse562 ^ (_cse562 >> 0x1b)) * 0x94d049bb133111eb);
        _cse567 = ((_cse564 ^ 0x4a34afb8ff643606) + 0x9e3779b97f4a7c15);
        _cse566 = ((_cse567 ^ (_cse567 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse565 = ((_cse566 ^ (_cse566 >> 0x1b)) * 0x94d049bb133111eb);
        _cse560 = ((t8 - (_cse561 ^ (_cse561 >> 0x1f))) ^ (_cse565 ^ (_cse565 >> 0x1f)));
        _cse572 = ((_cse564 ^ 0xf8ef9cd245c68cc6) + 0x9e3779b97f4a7c15);
        _cse571 = ((_cse572 ^ (_cse572 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse570 = (_cse571 ^ (_cse571 >> 0x1b));
        _cse569 = (((uint64_t)(((((uint32_t)(_cse570)) * 0x133111eb) ^ ((uint32_t)(((_cse570 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse568 = ((_cse569 != 0x0) ? _cse569 : 0x1);
        _cse576 = ((_cse564 ^ 0x40f4b8f4d8b92bd) + 0x9e3779b97f4a7c15);
        _cse575 = ((_cse576 ^ (_cse576 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse574 = ((_cse575 ^ (_cse575 >> 0x1b)) * 0x94d049bb133111eb);
        _cse579 = ((_cse564 ^ 0xef97f95dd37f7921) + 0x9e3779b97f4a7c15);
        _cse578 = ((_cse579 ^ (_cse579 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse577 = ((_cse578 ^ (_cse578 >> 0x1b)) * 0x94d049bb133111eb);
        _cse573 = ((t9 - (_cse574 ^ (_cse574 >> 0x1f))) ^ (_cse577 ^ (_cse577 >> 0x1f)));
        _cse584 = ((_cse564 ^ 0x5d4cca3769ddc3e1) + 0x9e3779b97f4a7c15);
        _cse583 = ((_cse584 ^ (_cse584 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse582 = (_cse583 ^ (_cse583 >> 0x1b));
        _cse581 = (((uint64_t)(((((uint32_t)(_cse582)) * 0x133111eb) ^ ((uint32_t)(((_cse582 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse580 = ((_cse581 != 0x0) ? _cse581 : 0x1);
        _cse588 = ((_cse564 ^ 0x372146fed1fde106) + 0x9e3779b97f4a7c15);
        _cse587 = ((_cse588 ^ (_cse588 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse586 = ((_cse587 ^ (_cse587 >> 0x1b)) * 0x94d049bb133111eb);
        _cse591 = ((_cse564 ^ 0xdcb9f42c4f090a9a) + 0x9e3779b97f4a7c15);
        _cse590 = ((_cse591 ^ (_cse591 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse589 = ((_cse590 ^ (_cse590 >> 0x1b)) * 0x94d049bb133111eb);
        _cse585 = ((t11 - (_cse586 ^ (_cse586 >> 0x1f))) ^ (_cse589 ^ (_cse589 >> 0x1f)));
        _cse596 = ((_cse564 ^ 0x6e62c746f5abb05a) + 0x9e3779b97f4a7c15);
        _cse595 = ((_cse596 ^ (_cse596 >> 0x1e)) * 0xbf58476d1ce4e5b9);
        _cse594 = (_cse595 ^ (_cse595 >> 0x1b));
        _cse593 = (((uint64_t)(((((uint32_t)(_cse594)) * 0x133111eb) ^ ((uint32_t)(((_cse594 * 0x94d049bb133111eb) >> 0x1f)))))) & 0x3f);
        _cse592 = ((_cse593 != 0x0) ? _cse593 : 0x1);
        t111 = sub_1f3c((((_cse560 << (((uint64_t)((-(((uint32_t)(_cse568)))))) & 0x3f)) | (_cse560 >> _cse568)) + 0x1840), ((_cse573 << (((uint64_t)((-(((uint32_t)(_cse580)))))) & 0x3f)) | (_cse573 >> _cse580)), ((_cse585 << (((uint64_t)((-(((uint32_t)(_cse592)))))) & 0x3f)) | (_cse585 >> _cse592)), &var_590);
        t112 = (*(uint64_t*)(((uint64_t)(&var_168) + (t111 << 0x3))));
        t113 = var_160;
        t114 = (*(uint64_t*)(&var_158));
        (*t4) = t112;
        (*(uint64_t*)(((uint64_t)(t4) + 0x8))) = t113;
        (*(uint64_t*)(((uint64_t)(t4) + 0x10))) = t114;
        return t112;
    }
  }
}
