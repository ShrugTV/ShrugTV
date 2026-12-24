/* Vectors for tests/test_minisig.c, made with Python (hashlib and tools/minisign.py, whose Ed25519 passes RFC 8032
 * 7.1): the hashes of all lengths 0..599 of the bytes i % 251, chained, and signatures of such messages. */
#define SHA512_CHAIN "cab6767eea5aea86ed7ade157a21af752aa385f53ab98aee9a25bd3fa00a87eb"
#define BLAKE2B_CHAIN "00503b2a79b904ffb82a3859b5c56cba04daf570fe4c23358373e8af07421e21"
static const struct { int len; const char *pk, *sig; } ED[] = {
    { 0, "06845a5df264c52646bf8f0d1c915e0c182da9e8669cb30331307886edaff9e7",
      "896954e859dbb64c77b73480c35db9025d143cba9df8d6ed4a97ae6c5f58ae50"
      "55c5d6f6cfe225afb7afca954aaf985c960a9eb2a31d4ce31193d2bc6e7bcf0c" },
    { 1, "42fa0fc4407be2c403566333963aa394dfc3f6081de8193a68e477334817aa2d",
      "7cf875ee557e6f168505fca867f91c3547666a751f0152bd8138a679efbb3af9"
      "4a8a132c5ba598174a65b0e0e25227a87c1e5739d5f8bbd6ad4bed0bd811e406" },
    { 31, "b3ff5c6edc305d9bd466f3d6d3f645f21d5c948570fdbc844a784863a8425786",
      "d32a69cd9db863a195b630c288743b8f8f160509149bef6abb4baacb6f2eb58f"
      "e334873cef8ce68319ee35d0c4a5bdc6392cdcf2e914314473b7290d33b5670b" },
    { 32, "4e508449c221ad226b3f40d9628f35371bede713cfcac4b6d2defe53115dc400",
      "1b1ac24f7ec95830549b65abd06e74bfea1c98be1a28e54a643bb70b5212ae98"
      "965b9536a6d148f76335cba29965f3d6e8b4fbdd8384813c19db6ecc0c3c7c01" },
    { 33, "ddd537c31e22fb703178ca80d12e7856e98b94c7b76b187c81e7e4e98b485500",
      "96fdcde8b6ea7c96dad3b8233e6cd247ff82bb01d1c3d6769af5e80cc4cd3f8e"
      "ce25881db3c425da031a71beea83a67f723c095c36c7e0537ddc467d187e3904" },
    { 63, "317088ad6865ccbe82d0a6a781c24faf1297799b1aa05910b6df2091dd82fe91",
      "c192c7ece5c6f26fb890789f9e20fe1c92d6e9508a36a992f68b2bc4d64638a0"
      "d7e6486835f28fa59a88d3644941c6f61043a9ae80cff01561b038dbc6357007" },
    { 64, "5b95fbe0b7f10034426d41f7d10fbf611e6a6f9f9452c7b935af5a3dbb5777a3",
      "b3aaabc271a271ff66a4c18d7a2babe2c3f27ce1dab39ff65538b614ab77dec8"
      "853be8af64c000e2535f3724b02ca42703149f2f42bb673a7c4ec4c75a41c10f" },
    { 65, "60b521acfd5639fb9e6307e87b6adcff47c913c52b00ca87c925683492a8b454",
      "4592c92236f803813f248cfceec713658a57074afaa2fd929573b562b8525965"
      "c8e5dfc101df4e09afcfdc1b7c2e525e295ca55be27cf5e41d2c5eee904aa401" },
    { 100, "44a4821fffe6b2ddc9ccaf7ce9227756e0ef825508b41ad56895ddf789396d3a",
      "f7bb26aa4f87ec75763781ce2250d20cb72e94157b6514469af9b2ec96c60941"
      "e4bde0d41b070e92526e51c8bd86141fc04b1f0e0bbbf46bba7697461992150f" },
    { 111, "638afe97897c67efc79defb2fe38e2c0463ecbfae8641040f2e43bd0acdd96df",
      "bdd2292471ed6d87c7111776915377c5d10912d035c7399414162faabb4e9f5c"
      "53d3f222d84c1a27295792c687626ff63d6edd97d0766f0ce1ff860d0de35903" },
    { 128, "01652ce8d06d4e7e560495b5546c0c1b3065b70fe92168e177fbf663cc00236f",
      "a432bd72e0d2b0fabb3cf8593e17966eff9d53053bad48d581faa83acc1e319b"
      "d4efdfeae76ffc80ca1e51a737f5c26c97f1748cca74ff4c06f1f6d4cf04a30f" },
    { 500, "dd9b4cc4b84bad294675a9196b69766004b8e917709e7ec2c6edb60b6d363dc9",
      "86f9f331e3a3ce7a23035f804f2df2c471ebba96a9e1234da39783c9b1350dda"
      "ce173a62073dd9715e09c0c81ec284dc5e8a77061634a76f6bd51285ac3a9709" },
};
#define SUMS \
    "0000000000000000000000000000000000000000000000000000000000000001  shrugtv-setup-9.9.9.exe\n" \
    "abababababababababababababababababababababababababababababababab  shrugtv-9.9.9.apk\n"
#define COMMENT "ShrugTV 9.9.9 shrugtv-setup-9.9.9.exe=46204827 shrugtv-9.9.9.apk=16279412"
#define PUBKEY "RWRURVNULS0tLXIwCizIsvVm3X6ao6sffZEBRD1QxYycCoTi6T2lXDV/"
#define OTHER_PUBKEY "RWRPVEhFUi0tLUa32rCctstiokZ4KhXi7HnJuMENCPkE+olBl8Jtg7RH"
#define SIG \
    "untrusted comment: signature from the ShrugTV release key\n" \
    "RURURVNULS0tLRENheN8rAQvLNwoCPlmws0/eRJZBGhg08I0Bu9h39LcbxTWo8eCXCJVfmb0wdIkUWXqIcs4itOz5+ToPT+iOwM=\n" \
    "trusted comment: ShrugTV 9.9.9 shrugtv-setup-9.9.9.exe=46204827 shrugtv-9.9.9.apk=16279412\n" \
    "BDVX8tY/iDNd5AUJQeTIjkdh8R/xfxmMfK5jJR89o19nCPUOCvxrYVN1xf0LWGHipJGT2cXH9M7QSJd3qSclCg==\n"
#define SIG_OLD \
    "untrusted comment: x\n" \
    "RWRURVNULS0tLU+/LaFhc8wEIr1uUdCRqwsnZ2kFLgcDaTAhEjyHh3HAFAL7oNPLkSy+QyYRD4hnVaRkDvdXYmSjHmk9Vh0M4QE=\n" \
    "trusted comment: ShrugTV 9.9.9 shrugtv-setup-9.9.9.exe=46204827 shrugtv-9.9.9.apk=16279412\n" \
    "n5JfqAZa8IRRKdTzcfHkOM+ILOVDa6UKwP/dLnNOI2A4ZGqSz52tDFq9ePjVFuKrcDmUJnY9Uvhck38vBAbNCA==\n"
