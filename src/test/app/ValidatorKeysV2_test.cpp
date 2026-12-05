#include <test/jtx/Env.h>
#include <test/jtx/dilithium.h>
#include <test/jtx/envconfig.h>
#include <test/unit_test/FileDirGuard.h>

#include <xrpld/app/misc/ValidatorKeys.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/base64.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace xrpl::test {

class ValidatorKeysV2_test : public beast::unit_test::Suite
{
    struct KeyTypeTestData
    {
        KeyType keyType;
        std::string name;
        std::string seed;
        std::string tokenSecretStr;
        std::vector<std::string> tokenBlob;
        std::string tokenManifest;
        std::vector<std::string> invalidTokenBlob;
    };

    // Test data for secp256k1
    KeyTypeTestData const secpData_{
        .keyType = KeyType::Secp256k1,
        .name = "secp256k1",
        .seed = "shUwVw52ofnCUX5m7kPTKzJdr4HEH",                                  // seed
        .tokenSecretStr = "pncRi8vxmcYSyZthWb2izWprjPo1194DArBoMju8HYg8X8mXnuT",  // tokenSecretStr
        .tokenBlob =
            {
                "eyJ2YWxpZGF0aW9uX3NlY3JldF9rZXkiOiAiMzU5QTU1ODY3OTIxODdEMDM4Q0YzNjYxO"
                "EQxNkU4NEI0NDM1MzQ0Njk2OUYyODE1RTM2NTVFNjM4QzY4Q0M4NiIsICJtYW5pZmVzdC"
                "I6ICJKQUFBQUFKeEllM0RhV043bTF3SndqRzhUNGdFcGhrcGc1dmlZTEZJTms2ZHBycVV"
                "1MHFjUm5NaEE5NjRxSVF0czlMckpKSGtOb1RFaGVDZ2FuMWFOWGd2M04rRGc1OUpMdTQ1"
                "ZGtjd1JRSWhBTS85akU0cXBDSEJzUHBnNFhSMkFhaHVqY3pYK1hDa3k0czgybk1EZkx2N"
                "0FpQXZ0cndWdTdaMnBkU202Y1VZTE9scWtObUpIdGNtVXFDbzY5UXI4Z1ZnclhjVGRtRn"
                "NhV1JoZEc5eU1TNTRjbkJzTG05eVozQVNRRkNKdWxNeEV1QnZvTXRSRjRIUzBJdEZUMWF"
                "tQkkycVBQWU5BaThMekE3QitqMzdiTGtodlltcVErczBLdUY2VUVLVGFCdG5YWW5uQ2hE"
                "UDc2N3ZkUWc9In0=",
            },
        // tokenManifest
        .tokenManifest =
            "JAAAAAJxIe3DaWN7m1wJwjG8T4gEphkpg5viYLFINk6dprqUu0qcRnMhA964qIQts9LrJJ"
            "HkNoTEheCgan1aNXgv3N+Dg59JLu45dkcwRQIhAM/"
            "9jE4qpCHBsPpg4XR2AahujczX+"
            "XCky4s82nMDfLv7AiAvtrwVu7Z2pdSm6cUYLOlqkNmJHtcmUqCo69Qr8gVgrXcTdmFsaWR"
            "hdG9yMS54cnBsLm9yZ3ASQFCJulMxEuBvoMtRF4HS0ItFT1amBI2qPPYNAi8LzA7B+"
            "j37bLkhvYmqQ+s0KuF6UEKTaBtnXYnnChDP767vdQg=",
        .invalidTokenBlob = {"INVALID_TOKEN_BLOB"},
    };

    // Test data for Dilithium
    KeyTypeTestData const dilithiumData_{
        .keyType = KeyType::Dilithium,
        .name = "dilithium",
        .seed = "shUwVw52ofnCUX5m7kPTKzJdr4HEH",
        .tokenSecretStr =
            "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"
            "XCr",
        .tokenBlob =
            {
                "eyJ2YWxpZGF0aW9uX3NlY3JldF9rZXkiOiAiQjExRUY4M0IwQjBCQUE2RUVFMENBNTE0O"
                "UIyNzQ5ODQyRjY3QjBDRjUxNjE0ODk0Qzk5N0YzRERCQTUxODM0NjU0NDMzQ0NDQTM3RU"
                "E5OUYzRkI5QjRFQTA3ODRFQTNDOTAzNUU2OTE2QzMyREVBRjNDREZGRjg0MEVCRDdBMTl"
                "COUREMDA5MzE1RkM3NUUwNEFBMzM5QjI1QkQyNDlGRkM5QkQ0NTc4QURBRjcyQzUxNjEz"
                "QjRDMEMyNjc2RTMyMjUwOUQ4RkI2QTkyMjg0NTI4NEE1MEU1MDJFNjFENzA2MEVEQjVBQ"
                "0Y1MUJENkJCNzMyM0Y4QjRCQjI5RkE4MjA5MDM2MjIwMzIyMTBCOTQwNTA0MzgyRTIzQT"
                "AwNDFBMTY5MUMyMDIwNTUwMzAwRDEyMjI0OEQ4NDQ2MTIwMjUyNDAxQzIyNDVCMzg4MEU"
                "yMTIyRTk4QjQ2MDUyMDIwOUE0OTgwQzkzMTQ0QzEyMzY4MTYwODg2QzgzODAwNUUwQjQ2"
                "NTUyODgwQzk0ODY2MTUxQzI2NUEzMTA2MjkxQzI2MTEyMTY0OTgxOTIzMDYyODQ0MDgyM"
                "TI1MjE5Mjg3MTVDMTg1MTg0MTYwRDBDOTcyNDBCNDg4NjAyQTA0QzE0OTg0NTAwMTA2Mj"
                "hDMzQ4MEQ0MDgwODkyMDQ1MkE0MjgwRTk0MDgxMEEyQzYyOTEyMzMxMEM4QzA3MDhBQzA"
                "2ODRDQzg0REEwMjY0ODhBMjYwOURDQjg3MEE0MTg2NDQ0MzI4QzQ4MjgyQzUzMTIyQTQ4"
                "MTg4ODEyOTEwMDgzMjA2MTRCNDI2RDA5MjgwNTQwMjg2RUUxQjYwQ0UzQTg2RDIzQzQ1M"
                "TkxODQ2OEM5MzI4QTVBMDA5MDRDOTQ4QzU0MTAwNjExMTUyOTU4QjI0ODYwMTQxMjA4Qz"
                "AwQ0ExNDAwQTkzQTY1MDIyQTc2QzIxMzQ0MURDODAyOTFBMDcyMDQyOTQyQ0QzODg2OTg"
                "zMjYwNTA0MTk4NkNBMjAyOUQyMjY5MTgzODAyNTBCMDg2RUMyMjY4MTUxODY0Q0NDNDg0"
                "NTIyMjY2RTE5OTQxMDlCOTIyMDQyMDQyMEQxQzYyNUEwQjAyQ0EwMzI2NDExMjI0MURCM"
                "zA0RDA0MTU5MUEwQjAyNUUwNDg4QzExMjcwNkU0QzI1MDQwQzg0QzU4ODYyNEMwNDQyME"
                "MxMTY4RTk5QjY4OTBBMjg0NjI0MTgyRENBQTg2NDBCMDA2RDYxOTAwODkwMDIwMUUwODI"
                "1MDE5OTY4NDUzMTIyODIzMzE4OUQ5Mjg2QzVBMDQ3MTQ5OTAzMDBDMzMyMjIxMjA0NTAx"
                "MzUyODA5NDc0ODgwMzAwQTQ5MTQ1MEU0MTY3MTA5QTYzMDFCMzQwNEM5OTA4QzIxQzY4N"
                "DRBMTYwMjFDQTEwREMwMzI1MjFCMzE2RTA4NDI5MTUzQTg3MDkxODIwODBBOTY3MTBDMT"
                "I4NjVDMTA4RTE5MDU2RTA5OTkyNUMxNDYxMTFCQjI2MTUyMDY2MjVCNDA3MEUwODg0NDE"
                "yMzM0MDQ5MTAyRERDMjg3MDAyMTQ0MTI0OTMwNTFBMzQ2NEEwNDQzMjQwQjgxMTIxODE0"
                "NDUyMTQ4MEQxMDgwQzgyNDA2REMzNDA1MTAzMjYyNUQzMjg1MERCMDY2QUM5OTg2MDAyM"
                "jA4RTQxMjA4RTEwMzIwMDBBMTgyNTA0QzA4MTExQjM2NEQxNDg2MUMzMDA2NjBCMDQ0ND"
                "RCMzI1MDkyMzY4MTQwMDQ0NUQwMDgyMjQ5NDYxMDUzQjY0MEUwNDQ2MTFDMTQ2NEM0MTY"
                "4ODgwQzA5MTAyMzEyMTE5Mjc1MDU4MzA2NTgxMDQyNTAxMDM0MDU0Mzg2OEE0NDQ4OUUw"
                "MjY1MUQ4ODgwOTEyMjM1MTIwMzQ2QzE5MzgwQ0EzQTI5MTA4MjQwNkQzMDA2MjIzMjEwM"
                "TU5MTIzMDE0MTQwNTQwNDg4NUEwMTY2OURBNDg2Q0Q5MjIyMTQ0OTgyOTBDMzc2RDAzQT"
                "QyMDA5ODY2OUM4MzQ0QTkxQzg5MUQxMTAzMjQyQjAyODRCODQ0RDEyQjMyRDEzMDkyNjg"
                "0NDI0MDAwMzg0RDgwMzI4Q0RDOTI0RDAzMzk3MDlCQzY4RDRDMTI1MTIzOTU4MTE4MDAz"
                "MDBCMzQ4OEMyQjIwNDFBQTE4NUQ5OTY0NTBDQjM4ODlDMDQyQ0QwMDYwMjYxMjg4OTkwQ"
                "jIwQ0UwMjIzMTk4ODI0RERBQjQ4RDBCNDkyODIzMjM0MTQxMzgyQzA0OTgyRDE5OTg0MT"
                "U4MjI2NDI0MDcyODkxOTgyQzE0QzEwODAwMDUwOTExMTc0MjAyMzQyMjRBQTA2RDIxMzg"
                "zMjgzOTAyOUU0NDZCMDUwNDUzNzgyMzk0ODI0OUVCMzI4MzdFOEREQjRENzkwRTRDNENE"
                "QTlGOTg4NjVDN0UwOTY1MkFFQ0M3NjVBQzJDQzUzRDU3NDZCMzBDNzJCOTcwQ0U1OTJGQ"
                "kFBMEZDQzc2RjhCNThBMUJDMEYyNTc3OUM1MDc1QzMyOEY4M0MxNEEyMjBFOUZDRDMxRT"
                "M3MDlDQjU0ODYwMjI0NzRCRjI3QUI1NUQ1OEQ4OTY2MkU4RDhDOEVGOTFBQzA5RTkxMUJ"
                "GNkE2OUZBN0IyNjU3NjQyRDVBMzk4NzA4QzdDMUU3MDlERUNFM0E1MDRGQjBEQ0Y0ODQw"
                "OTY4QkE2OUY1REU4N0M4NzIzNTRFN0M2RjIyRDg4MjU2NkFBQUQ4MEFBQUMyQTFGRERDR"
                "TY4RDNBRkJBMEQxREZCOThENDA1MjEzMjA0QTFEMzA4NkNENzU1M0I5Rjc2QTIyQUFGOT"
                "c5OEZFNDM1QTU3MEZEMUQ2RTIzREMzRkJGNjUyMkUwQkM0NDc3ODJBNkQxMzQ5MUY5MzF"
                "EQkJENjk4RDA0MDc0MzU0MTYzM0Q0QkJFREVFMzEyMUY5NjA1MjFCQjFBRjIyRjIwMEE5"
                "NzI1MUExODg1OTNEMjNGRENBM0QzMjMzMDFCMTFCOTNCQTJBMjJDNUVEQ0NBMTBBODc1N"
                "0RBMDVDOEREMEVEMEM4NkFEREQ3MEIwMEE4NUVBRkNEQjhGRDE4NTc0NzhFOUI5OTZGNj"
                "hCODMyNTJDQUM4OTlBNTc5NDJDQTgyRTVBMkQyREJBMTM3MDc2QkNGQkU5QTRENzkwNEI"
                "5MEU0NzVBRjIyRkVBMDc3MTVGMDY1QjgzMjdCN0MxNTU0ODI1MjlEOUVCQkEwN0EzMzk0"
                "MzU0QUIwNTFBMEJBNDBFQTk5NjRFM0QxODJEQ0VGQjEzQzNERjA1QzA1RTg4OUVCM0U0Q"
                "TAwQTk2NzkzNDg2NjEyQ0ZENUY5NDk5RjI5QjIxQTg2MTMzNkIyNjVGRDIwNzRCQ0M3ND"
                "Y4NDRGOUZFQTM0OTU0RjJDMDc1MjUwOTZDM0IzRDIxOUE1N0JEQjEzM0E2MEQ1QzBFRkV"
                "BM0JGRkE2RDY1QUFBN0NEMTkzQkY1RThBQTI5RTYxNUMzNERENDM3MjM0RjBEQkM1M0Ux"
                "Njc0NEJGODREODUxRTcwMENDMjQyREEyQUM5RTM1MTJGNjdBNjcwQjVGQTlENzA0QTM1Q"
                "zI1QjBFNTc3NEVBMkE3ODc2RjE3QUEzMkZFOTFCNDE4NUNDNEE0NkI1OTdBNTU0NkI5Mz"
                "kwNzRFNEVBMzVGQUJENDk0QjEyRjI3NkYzREI4OUFBNEJCMkM5MENENDA0NTNFMjM3Q0I"
                "zNDY4NERFQjVDNEM0MzY0RDEzMDRCQ0QxN0EzRDYyMTJBQThCQzVGMjU5NThGQjJCOTU5"
                "MTZFOTZBRkIxMEEzRTAwRDI2NUFCNDYzNjMyQjMxRDJBQzk0Q0IzOUJDMzMxODE1NkUzN"
                "DcxRTQ2OTlDQjlBNUJFNjUzMzhBOTZDNzRFQUNFQzFBRjdDMkQwRkVBMTA1NTE1RUNCRE"
                "MzNkI3OUY4NDJGNzk2MTdCM0YyNjY1OEQyRURCNTY1MTU0NjU1MTRFQzkyRTM0NjM0Rjk"
                "1MzA4QkQyQjQ2OUY1MzA4NTRENzQ2NDMxMzY4MTcwOUYyOEIzNjJFQ0VCRDVBNzJFMUY2"
                "RTdCMURBOTQ5NjUxMzE1QkJGMTQ3NzE3REYyMDlEQTY0MTI1Nzg0ODMzOEQ0MTkzNEREM"
                "kM1OUM1QTc5RUVDRjg4MDAzNTQyN0NENkQ5MkVCMTI0M0RCMzQ3REI0MkRCNkYwRjcwN0"
                "FCQzk4ODE4NTkwQTAxRjQzNzI4Qjg1RTY2RjMyNzc4QzJDNDQ2QzQ5RTcyMTJGMEY3NkE"
                "3Q0YxN0E5RTAzNjgxNDg5Qjg3RDFFQkY2OTZEM0UzNEEzOUI1OEQ4OUZCOUE5QjM1ODMx"
                "MDE3QUE5NUU5REUwMDJGQjRBM0NGODkwQjZERUQ5OTRGQ0FERjdCRjI1MThBOEI1ODhCN"
                "Dc1RTJBQzQ4N0E5M0Q2MzBFODk3MThCQTMwMzA3NDYwMjY2MUExNUIwOTEwNTdERUQ3MU"
                "U2MTVDQzdCN0Y4REI3RTQ0MkE4MDQ0REJDNzY4MDNCMjRDMkNDNjZFODNENTBBMjFFMkQ"
                "3M0NEQzdGRDE4QkZDMzIyNjk0RkEyMjAyQ0Y2NjIwNUU3MDM5NzFFQjE0OTg1RjlGNkRF"
                "ODkyMkQ5REY1NkQwNUQ3ODQ3Njg0RkY2QTc3QUFGNkZEQ0I5OTVCQzNGMDIxRTg1NTNFR"
                "EFDMEIzRkY3NEM3ODIyOUY5OTQzREQ1MzI2MjZFNTg5MTVBOUQ3MDQ4MDdBNTRGRDZFMD"
                "VDNDFEMzE2MzRDRTEyODEwNTRBRTY5NjJFQUVGRDg3NEM3MDJEOTM2QzNCOTFCMjhFNzk"
                "3OEQ0MkU0MTk5Qjk5OTY3MzUyMDAwMkYwQkFGQkY4MzA1RjMxQUU0NEY4ODg1MTQxNThE"
                "Q0YwQjNDOTJCMzg1NEY3RDFERjdFMUVGMDhDQ0E3MTg3N0NDMzNEOEEzQUIwMkE0MUE5N"
                "TA1QjJGNTNGQUU1OUU2OTk5MDUwNkVBQjAwNzVENEE3QjkxQTA0OTEzNkEzNkIwMzlGMD"
                "YyRjE4RDIwMEJGQ0IzMTJFRjgxREQwNUUxNkRERDg5NTI1MjhGMThDNTUyNjhFN0EyREN"
                "GQkVEM0NDNUE4RUE4NDlCRDBDQUExRTYyOEU5N0ZGRDM3QzJENTNFQ0VDQjlFN0JCMTQ4"
                "MTg5RkM3MTkzQ0VFOEFBMkMzRDNEQjNFQjMyNUIyRTM0MTU4QzNCRkQ3NzI3NDE5QkQ2R"
                "kQwRTk5MUUzNkREMUVCRUUxQkY0NEYzMjU4MEUzOEUzMDI3ODYxMjRFNTEwMjRDNEY0OD"
                "dDMDZERUU4MEEzMjEzMTdDNjhEMUNDNzM2NEVCMUZFMTRFOTY5MDZDRTZGODgwNjE2RDU"
                "0MkJENDNBNUI0RjIyN0M5NTU2NDMwQUU5NzQwNjRFQzBGQkNDM0RDQkY1QjA2OTM3MzU3"
                "QjE4MjMwRDQ5Q0E1MkQ2QTZFRjFCM0RDODYyOTg1MzQ3RUE4NDU2MjJFREVFRTYzQzZDM"
                "TA4Qzc4NDkxNDczQjIzMTU2MDBDRkM3N0VENzJCRUZEMThGN0FFQzkyMzRGMjVFNDAxRD"
                "VCRTE5MEMyNENBRjE5NUVFOUE0RkJBNDZBNTY0NzkyN0JBOTM5NzU4QUY1RDY0RTA0QkY"
                "1OTQxNjlCMjk0MzBFRjc3OUU3RUM2RDAwRkJCOUNEMkQwQjJCQ0RCODUzQkZERTMxN0Qw"
                "N0QwRDYwRjFENTMwQUMxNzNBQzhFOUQwMzlEMjdBNDI4MDA3RjU5MDgwOEE4MjRDNDI2O"
                "ERGNjAwNTk3QTMwMkJDNjEyNTZCRTBDQjRFNDhBNjIzMDgzNzVGMzQyNEMwNkY5MzdEMT"
                "VBNTNCRjEwRjg2ODEyQThENURGQTREMTU2QzEyMUJCRDQ1MzNFOUExQUFCNjhFNjYyMTk"
                "5RkY5NDUwQTRBN0M0RTRFMTBCQjhBMjNBQjI2MEY5MkVFMzIwREQ0RUFDM0Q0NDM0MTUx"
                "NzVGRjUzQzc4MDMzOTg4MERBQTlGRDRDNkU0RENFNUI1N0E3RkUyNkM5OUI2NzJFMTIzR"
                "TA3RUE0MzE3NjlENENDOUJEQzk1MkU2RjREOUYyQkFEMTFBODdBNTlFM0Y3NEU5QkY2Nj"
                "JGM0Q4ODQyNEJGRTYyRkZCRUJEN0Y5Rjg0RDAwMUI3MDhBOTUxMEVFNTQzNTZDMzY4RUV"
                "CMTY5MTNEQ0VDQTgwMUUxREZFRkI3MERCMDBFREQ2NEY0NkIzNTlCMUZGMjU2MDU4NUJF"
                "OUM0QzM4N0FEMjEwNjQ1OTVDQ0ZDNkU0NDZFOUFGQUUxMDVCQUU5MDhFOURCRDZDMkNDN"
                "EFFRTlCOUZFQjE1QjRGRDAwMzBBNzk1M0MzQ0M3MzlGQ0RENTlBMEY1QTQ1ODFDNDM0Mz"
                "NENEI1NkU1MDkyQUJCOEI0NTQ2NkEyMUYzM0Y2OTU3OUI0QkZCNUUzQjFDNDBBRUQ5QTY"
                "wODE0Q0IwQzZBOUVBNUY5NEQwMUJEMzA0NDBDNDYxM0M4OUNFODg4MEQ5RkYzODVBMzQx"
                "MURBNjgwOEExNEZEQjkxNTUwRTJEMENBQzlCQ0E1Njk4Njg4QjAyNkIyNzJBNDZGMzNBO"
                "DMwQjBBNzg2NjZEQzEzOEEyRTRCMzIxRkVCNjRGOEQyNzNBQTk5OThGQ0ZDQ0Y2QTJGRU"
                "QwQTgwRDAxQjBGOEFERDk5RjcxQjkwQTlGODhEMjhEODREMDcxMTQyRTY5QzYxM0NGMEN"
                "BMUZDNTVGREY0OEMwNTlENjRFQzBEMTAiLCAibWFuaWZlc3QiOiAiSkFBQUFBSnh4Vitz"
                "MHdCOVE5VUNFZEJRVW9kMHhYaGhuNFhhTktMUm9HcHdsQ3pkdEVGUGxzajZrQ0huaDVoU"
                "jdpOVFQcEZjTmI2K2o5Vm1oQ1B6aHRNWER5RWFQSFZrMGc0M0FWMjVxT1oyYm5QdHNHN1"
                "RyWnJGUG9SQ24xTUZQVmx3dGg1SGQ3ZjRyRW9ySFA2RytSY2MvcXh0cytNTlVkRVluc3B"
                "pcVcySGpqa1JlYVFHTXZONmpCWForeEI2NU9NNHJrU1dSYkNGdms0UzZXVjFnWkpuVjBD"
                "NXlrM2N2WVNVb2RhanZEbDBOTWVpRDFtR2hBTUlIQXBjK2pVbG1sWmJYNERGK3BvK0w0c"
                "W9od3Rqa05uM1FPSHBJbDdhdGJwT3N4NTFmbHRldzlWUDRLMVE1U21uK2ptQmRsV3RKTm"
                "R5V0xZNE5VR0hGNzRHandEMWhueGlmZnlZYkhOc3NpdWo4NVYwYVJRcm9EcktLTFNyeUV"
                "iODhPa1ZCTnFkQkVoZGZwTUx1WS8rMk5mZE91QmRPV0hYSkE3N3k3TGY3V2NCSFpqZTBX"
                "SFpCNE4vTE1zS1F3Y1dwekVWaTJsdUo5QjVqNDd5eWY3cDZ6UU1ML2pUVDRiZ0QzQU9Ia"
                "2dNWk1LaDRmdUJlTmd4OFlHaExVWTczTnV6amVnemVXeWVNMlFvNTV0d05GT1NGeURTUG"
                "hudmFvMitqNDBPSTJrcU44cGl5NjByMXNKR3oyWUpiTTFyYTN6RGpkTUg4UkRzdUF2MGV"
                "jckx0N1lGbmlHOHhQaHVHWTA2ZTFQLzk4ZFZZY1JzeUhJdXZXd1IrdUIwQjl5OUxRWkxF"
                "SUxMbTRyYXlWUEd3YXkvM2tVODc3dHlmYnZ0WnFCbEVLeUwxTTRFeWx1U3BqQm5LbkZDb"
                "VhYRmxERjNVZ2V5QzN5YmVXcDl1eXdObWN2V0drWWNJbzgzaEw4SDV6c2R6Zmtld3IrRG"
                "NJaU42aUpvWUliVFFFcWM5Q25oclljRnRrTFc0MmlzMGxTaXJCN1hqelBjU09JcmNTci9"
                "CN0lqay80MmYzM2V4UXo3eTVMbnpNcDZLUWx0ejR6MlRoSHM4cUY2TnhXc0NUbGxobnlL"
                "dGlpcmRGSkkrM1JIN25WZ3FwTnNwblY1T1BFcVRJV2YrSkdwaEVRbGZJVnI5ajRhV3pCa"
                "llLMHpHUEx5ajRrbjdMMzZJN3cyRWlDd1F6RUVKQVMzOUgrcDZXazFRekdLaU9ZSVgya1"
                "ZETkR1aDNpalZwY282cysyVEZTdWxINlAzaGxVdFZRWDFUdXVXODFMVk50NWt2cTFWNkd"
                "0V1UyVTZHZnluSlJURStKNFF5VHJHSUF6d2grMG1MUmZsdjJGUlVIaWpmQUJuRlJZNWFh"
                "Z0p1dEJYT0MwWWNZY05MbWZ0cjRJd3dySlZiRlZFMXhIbG5pem9kMXFKandCZkhBcEtSa"
                "mpQVVRZS2ZXU05mNkVySE9pblI1WTZQMmliVUQ3Y2thVTFWcXRYWDdOYVZtUEErYnlqUk"
                "REZUFEUWgyZEp1c2FWWVltclBIRVpPWnZLUWNPYVZnUG1RZnBqM01zOHRwcWhpckdDN0N"
                "FQUY3K2tEQ2F3bW01Y3FIODIzaTR4b2d0Rm53dE0vOHk0Zm9HTExObTVrQnc3M2tmRWxy"
                "N3NhTnZOM3k3VzFqbmJxcHMvbnJVeDZxcUQyQjNndjE0ZE9tb1lBK1cxaHlxS2xnWk5PN"
                "W9reWw5VDJaRHpsdDFycFROT09zNzlnNEVCWk9ZWTJZQitiVG1ZZTlmVHBMeXZUWnptNW"
                "hySjArK2VKaVZJTVI2Q1owRWVXekg2OUpycXdNNGxpSGhtdjRlc2RYbXh6OFY4U21NZFN"
                "iZkhPeDZHS05WeTVzUDc5blc1VllsaWdKVkgrc1ZCY084UzhYakNmaFlMaDZYeTV3bUVv"
                "dFF0a2JBbGFqaHQzTWZuMWp2Q3hSYnJRd3FibEpEN3hvTE40YmhGOTA0K3VTaFkxSmp4c"
                "mpieWIvT3VZbjFaQUVFWHJ5Q1puKzMzbXVDRndLK2p0Y2l0b256NVpGVjNTWllBSThjbS"
                "szSUphVnQxWXdBbDZTRnB3Wmxxcm5OQmZ2cER3UFF2NStobE5pQXVLS3ZGV01wQXE0K01"
                "aL1hlNFFKblp1UFNQdnVEN01xaXRmMWl1OHVPWlBJRGs3L2pXaUpob0NIQWIvUG82R09D"
                "Z0VlWE1iRjNtVXQzWE9kbDRyajF4ZDMyVG1YR1drcGZpdkdzK3c3UEE3Zmg0dVRtZTNjR"
                "zFZSURCRTZQckZnODZheU0vcUdUcmJsWHI5Mm9RSHE1U3drV2VPT05jOFZmc1I3NE93c0"
                "xxbTd1REtVVW15ZEpoQzluc005UllVaVV5WmZ6M2JwUmcwYnEyWmtuZFBtcDdzQ2JMMGJ"
                "qYS9Kcm5URW1NU1ZaWmVFamhNMFpMTFNOTElXVENPdjcvTmI1Z2V4eFZPK01NaXM3RTY3"
                "bFZMTm5UL3pLczMvVUZaWXQzVW9jeGNxYkdueVBoZUQ0VkZ6amFuVEFNdEc0a0F4L0NLV"
                "1V4MmlDclRTRmdpeFlqc0VhbCtTVTZBQ05aRzhUSTc1bDNmVDdleEg0UUR2VnlLWXNad3"
                "JuaHk2RWh5VzhUWW1FMTNndE92eU5Pc2pRWjNEdW9icE5GS2FWUzB3anVsTnhnUGUrNjN"
                "zNWRNUTRUMUtXVnBnekRaTHRhcFlNSUxmYmdQa1NsNjBVaU53c09USU1zRzZ0SEhDMjlt"
                "TEpZUUZDK0x1eXYvN0xUZXZBR0wzY3ZrNHpCME5NblY3dU1Mam4yemZ2Tkt6Z3lQWjVvQ"
                "XFoY3Q5Q1lpaE12dis4SUh5eXBybVJNZ0U5aGFUby9HS3JoOG0zZDFsTFJxbE9zZVl4WX"
                "d0YlhrTmVZM1UzaGNsNjJlaEdqb1ZHNnFmL0pxVFNFSjRvV3JNUkl1SExTa2NUNllOSjd"
                "SRWMvaXVMUTVSTkdZRCt4ZFFGTUVTSXAyY1JSaXBpdEphekR3MVdybHFQVUVVeGZpZCsy"
                "eFFCNlk3aFpzYmxBaDFqRXdKeHZEWFBxRUlXOEFDb0pIOUZRblg1RjdueGhidEViMHFGN"
                "FJGdytLSFlsNkdwS1BZSU12dEluZHN5MlFRNUJmMVN2R0gycklhVzRrbkZzY1NwT2p1Mj"
                "c2SDF1TmJuZ1NvSHlyMXJwK0l6V0R0ZmwxQWZuQ0hUVTlpQ3V5S2FrNDlWMUI1RXp4M0Q"
                "rUS9BQ05yeHBiSFNMdmZJMC81VHJDa1N4ODdBeXM3SFdpOEVjVEMvQlFCdW1vajlnVjdh"
                "YlBqejJ1SlNRaDU4M1dBWWVwSGpxVVowblJBQld2eUF3emxGTVlTcmhkbTJxM09yM205Y"
                "0ZZbWJIVzhjZ2VsbytFc2tGRGhqYWVvUFNiOUlpTldjYU9FRk1EQTJoM3pFd2huZGNxaj"
                "hsZ21iREVQN2R0SGUyaWtOY0FGRDhIeGdrYjJVWkJqcHRWK0hSQWVnU1lZM09NNXE3MFh"
                "GQ1NKeE95ZUYyZTBURzBkdzlMVk9ZZXNUN05iMmwybE16TVhLbDdGZHF0Z1ZaNU9IUlRX"
                "Mi83T2R2VlZVb09lK2hib3laYjhWVUtWV0EwRVJxSGxob3FlM1pyRmZ4ZnlSTDR4SkI0V"
                "Wp3WVVvaTFaZUFkT3hLbk9wemY4UmdwWVZwK3BzMHMzcm5xRmdxaTAwZ0lwNzkydWVMOG"
                "tqUGlrek40RkpIdmxiaWZTZ2lSZDBLTW9ickJzNk1haGNlUnd0bG1RVmtmdWdGVFRmMUg"
                "5QVFyalZmMDc3ZTJMV29lV1ZXUGVmQTRmZmV5Qmc5N09tQ05HcXB2S3VnWENwcWhtSUU4"
                "QUUwcnZFSGJROW42Y0pxT2ZjUUVlbHhncnZ4MVM2RzBub2JIaGMxaldsMTgwZlBCWXM4d"
                "FhOQ2hBZVhyVjZ4aFQzL0pDbVIreHBmNzE1cTJFZDNnMnVFdlZKLzN4NnNaSFlIcVlKcH"
                "dCT1ZlZ1paNkdpRHJqUGFzVXRscXN0OGpQOGdBYW1TUzdpYXFQSDZuY1E0YzB2bDROZS9"
                "tQTVvVWorZEd5VnhMczhteFhWNWxuZmdLSy9uZEdKTXgxMEtxYTVEeCsyN01UeE9xOEU4"
                "OEd6NGltRjJTUklYUjhkQXVDWWhqay8rbHNwaDlPcDUxRXU5RWMrWGcwdTIrYUZwdEVLN"
                "XUrNG1pYSs4b2xWaE1vVjFUS3NmQ1VuSmE5SFJhVUdXYUcxRjBNRzNOdkVXRXFCdWdOK2"
                "IvajRmZGxqRUU3ckZ5K1ZISmluc2RFRitHMjBtOVluMEZ5V0NubkNKRGx3bmN0V2M3Q3N"
                "NdnRxQTEwSUpBTHB6TU5EM1EwOVpHRG1ISFZDckVMM1NTTlRHVWZsZW5FMGhkclNJWFVl"
                "enNXbzlmZGVlOU9WY0J1Q25Fbm84UWgwYzVNTmF0K015N3E4aTl4WWFSZ1FPLzRLbTQxc"
                "CtEOWc5cmRTWGZGb0dONjd2UEpDRjFndEd5NXUzVnU2QWRhcHVXdFpCMW1MbkdoY3NNSk"
                "pJZFpSTGk1L2hVQ2RGZnNzY0ZuUTRZdUNxZkQxZWJvOU1kS3BFTVlkbGRMMk1zT1ZrS3J"
                "udThQcDYxdHlyeklxWm9OSVA1L2NaYzczYWk5YzhSYUttM2JKczNJY0t4eDkyaktjMnY3"
                "ajd3Mi81SjdFdVk3WXhXbUJRRXd5WThrOUpoUDFSV3dsLzA2MGlRMFVnckRka3Bab3ZnU"
                "nRiQTAxVzJzZUcvSEYxbG5EcVkyQzJCTU94Qzk1bXI5R28wUkpDREptMWNxdkdmcStmN2"
                "lrSjNZaWNkdU5DTzl3WU0vMU9BakFkeHpoZi9NVzd6blh3cnFNOVNDOC9GNXYraFZvTWp"
                "4RWdhVFh4YW9UV0VNeHlycFkwa0ZUYUowQnRLU05ZM3pMWmZITVRaUmc4Y3JRcVRVZjla"
                "eHI4NHhsdzhieUkxK1dJM1F1RGJ4VTg3YWJucWRTYXk1ME82dkU5TDZ0enltQlRhM21Sc"
                "jlyN1ZHdTl3YXZZYmJxQWUwTisrM09CVzhaSFB1bjFwNHB5Sk1Oemo3aGpvQ0pmU2NVRX"
                "RObGxMaDFycnVNQjMxeGNVSVgxUk5nY2x1UUVRTVI0eGZaV2lGdDRCajMxY2Q3bDJjaWV"
                "YZHI0Z1VMemd1RE5rbGp4N3krTE9rSlZySU1IM1JTT3V2NkwrNkFsY3JtZlNxeTNYMmJ2"
                "T2crUkp0OXBZRFhTd0kwVlhqUGR6eExBa1UvZ2ZNaCtySzF3S0tmVXhTRG9KVG1pamV3e"
                "kZEdW1oQ09vNXlGdU1DM2pHKy9hWm5tNWRTODVkWVRMRjFoTHFWdWRCUVNSUXI3aVhmdF"
                "NMM1pIeW5JUERwNTlNRFZ1VVV5Qit3d1RJUzdQbHJCL2JvbmJMb3lmdVEybnRyelpkMjV"
                "LVUw0OW8zNGQrSFJBZTc5Q0JzeDZZam80WjBBTFZUQUIwUGdxZzI3dlcvNlNEM1l2SE93"
                "UnUwaVpHOWlrNDMxVDVnL0h6NVhYdlE3ZUc2UGhmZnpWemw5bk9wcWF0ZU1WSEVhc0VJa"
                "2licUZnNFk4QUFFV0dxbVRyaUtNL2dJN0VvSlpxOVhXVFJxbXBNTWJYTHpOSSsxbDI5SH"
                "AvbGtEZmxBYTdWZXlDSkgydnJUS29TZWw1TFQ4UDl6TW5qeGl2dUg2UTFjeFVPMFZzUCt"
                "CeFdFWHF6ZjlQakp0ZEJuNTlMaTBVSWlHM3AyZTFPV2pwSjRJRWw5bmFRdmJoaThzVVpK"
                "OWh6SnVkazc5VWh6ekRvZkVaNUM2QW1aRlJPM1pPak9QUldIek9wUlhTMU9ESWRYeGtDc"
                "VQ0QW9kYXc0eDdRZUtUOTB5dytFeGJ4NEh4VFo0NVFsNVIzSTR1NStNRGZkUjJ5WXl2M0"
                "5jbmw1MmxpdkUxeXRjUDdxaGxrSEpFcmd3UkExMnVKS29jUEJ0Um93Sk1OV1hqSWlqdVB"
                "KUHREbDRBM0Z2RUNMNjFVTUVvdElPQzZhZ2xYWGtzVExTTTArTDBoczhPS0ttUXJoR0N0"
                "Y25MWHRFKzJ3VjZaMG9BY0YzeGNnWno4elRDekR2ZUlqOWZqbnUwdzN2a2FPT0NvT1R6W"
                "lJSdGNiU2trRGxBYUI4UWxiYk5kQ2JSUDR4R1hDbThLaFRGTFlpZi94WUZmdVYrTkplZz"
                "RSRWJsNWRndFJkVjl4L1k5UGowNmVEeTFjdktBZGFmOTBvRVhTaEZoOS83THp5SnEvSHh"
                "KQTgxQW01V0JhZW9JVHhnazlCK2g2T3RjeVZxRjRVYkVBV0xSZ21PbnlwcldtbGRneXpC"
                "aFc3aWtxZVFOWjg5dElmYzIzYW9lQUd2eTlwaFpRLzhWZ3huOEVtUzd3b0xNajFsdnM1W"
                "UNOOEVLZlJjeWw3enFhRWw1WENqdlR6SGNMenp0TGVFT1pRc01BQmpGUTV1S2hObzVwQS"
                "9oTVcwNTlxWmdTYWxsL0JEbVFUaTdUeUcxZHNINi8rd3p2UWtXaE9XRzZZVjh1NnhtcEJ"
                "wdlMzakU0emJGTVQ1ekZJSWV3ZUdGWCtlcEZFaTVxVGlVdkM2T1VkcGJoQkIwdlR5bVlr"
                "d2VjQW1oOGdmU2oySWFVOXVDK0VjOGxxdjZUbWdpdUgzcWVpMnBBQnNPOUNqVlJnUk1uS"
                "kVYRUwyaTNZSVNtY3JvQ05zMmRPSFk4V0hxUHVtY1RWdVhPRDRuRG1KL0I5eTV1OTFybW"
                "94enBVUXhibndINEI1a1hTNk9jZmp4a1dkUXhyZlV3WHhieEdPRFlTWi9WMTYrUDRHNEk"
                "rV2NQdUtyQWNGdjc3L2NiMUluVWovUG1nR3EyRmE4NHVaVmoyK0ZEb3VJcy8wa2hxRHF2"
                "QUd5c2Q1Tmx3aUszVm9DUG9QellubGswZStTZFpITkY2aC9IMHBjTXhROTdqZG1lcGw4W"
                "jM1ZHNONnE2VXh2TjlyYTNpeXF4SWZJWmt6cFR1bjVMZWt0bHVXRVl0aVE4aytBRUdMb2"
                "8zemlpL1RGMW83SFhIQ01mcE8vOEkwVDBrdGF6NzFrRHFOWWU0N1YzTGtYQ1loUDBuTEl"
                "SWVdRakNhSTM0eEhiOHIvTDVZK3h0dDdsSHh3QzNLejV2N25Xb2diRVd0eTF1TW1TSmhO"
                "dDhyRXhkNmwzbVQwK1ZuWmVJTnJpZ1h6dDlvcy90QzQveWRWRGVoZ2ZnOTNiTGwxWFFTT"
                "GNxRkl3eTU2U0x2Qjh0RWhWZ21GWktaZjE3TDdMbGJML3NjUFBqK25aQXdoYWpZTGIyQn"
                "BxSHdTWDZRaU8ycEZaL0pwNDJJNUlXNW55UXNDeHQ4Ri9sVlRTMjE4cW9XeElhZlM1K3F"
                "XUk9XSFBoeUxaUXUweS9vYjNKRk1Ha29KQVBnc2dtYk5vT0tMd21vclg0Q3hoSHNrSS9q"
                "ZDVwdldlQWl4cDRUamFsMnphaGl4bGJlVHJOV0VpenpQTHBNeDAxWW44VVFrT1dJNWVXN"
                "UZPRmo1cFN3R29mSjVCRzc0M2Z5ejQyVnZ6YmdJaXV1N251ckUyNzdvaTR5NVpKaHlpbm"
                "g2YjRGZ0NKb1lEWVRDWDMvVGdpbWo2S0tMVm1PeWtCUGdsbDRQUmtNd3hCZjN4UXhGU3l"
                "hTnllVWFUK213Q2ZaUnNSNW9CUm9mMkQ4ZlNiOTI5VVc3N01CbVRQUXlhRzRGQzBSOXRH"
                "bklsRUtuMWFhNXFCcTBjMGpJS2J4YnB3dXByb2FPT0dqNyswTHF3MGMzR05PUEg5ZHBlS"
                "Hg2djNtT2E0RC9wd01RaWFBK0l4OHpQUlNDeEhTdFp6V2srK0E5SXVXemNkYzV1a05sdD"
                "B4YTdWbUwzZnJNTnBHKzJOOEgzY3ZOVHhMbTZqNTAzR216dXVzTTJIR2xnVmF1YktXanF"
                "xdW9MZU1WQnRrcjd5clBZMjFaTHJnbmpwQUU0SmVmLzkxOTI2WVBSbWxkTlZXVklORDM1"
                "MitiQ2pWTHRNbDdwRGVMRkE4Rk1UU3p4aEVqbDNNRFRYSGhrTFdKcVV1TWVaeGt3OVZRV"
                "VVsbVdXL3V1OUx5V25yaWxkUE5TUE9tYlBhYlpHNHZSUVc2aXVLdEpleGVrb2x3bnRsb2"
                "pYUGFOU0E0UGVnbC9KWHRaNU04d2Juc2FDTFNZWUEyaVFNYWU4d0RzSWVCMVk2b1YwY2V"
                "mRUhMM1JjaDdmNnVWYS9iZHY4eDdIclhQbjBUSmJqRmJGYTQ1TkFLazBkWTVLRmhnTUNJ"
                "Ti9yZWdRWkk3b1AvV0w0d3BkK3FUdnFpc3RKOXdSMVdtTXlqUE1iczBzZC90a2thaDAvY"
                "UNQd1lQeEVZalFja2FmaXFEd2FJR2lkMjVZbnlBK3RPUXhVQS82ekMzdFVNWER4YUlpcm"
                "82Q2pFZ3JHbnFRckRJM3YrWW5IOEk5ZXhjQlpDRjlYMXZJTlBoazllUlYxU2xyZlNCSGh"
                "Ydy93TUVZeDVwTjB4VmtKaDdYTUFtaHljdy90eGxtai9vSHBzRUFjWCtRU0lpTUlYR2JT"
                "b0k0S01rV21ZYzVIdnJDSmFHQUhSQXF3cEtNU2dKTHBRbFdmUVpOUDVqSlNZNzBibW4xR"
                "mJxUEFQcXl2R1h6YlFDN2h0Mjk5UDVjNUh4ZGpRZGg2Zng3U0t5c1h3WXdpY1ZKV0xPMj"
                "JSaXdZeHJBZk9mL3lFenEzY2JnQWhzM3ZCa0hxanQ2N1FaVWpvZDA2QTJOckFWaG5TdGt"
                "6VTF0blVFc1hkZmdFT3g3VUdKcEJkVit3WEVDTkNrVndvZjFqWkhncndZVTk4UWFBQVFh"
                "UW1KMmVYNkNtNjN3OXd3UkZoNG9MVDlEVzNlbXdlSHQrUk1iSENNcEt6TkFaWGlscDZ5O"
                "HdNM2s1dkFBTzB4YlpYbCtucUs4ek5EazlmYitBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQU"
                "5IQzgvZHhOMllXeHBaR0YwYjNJeExuaHljR3d1YjNKbmNCTEpzL2hZb0dpYTNRazdiZWI"
                "1V2Q0V0JMT2xreTFPWE54SmM1UW9mLzg0Szl6ZU04UExRZG9xZkd6YVpaVkppTDFGY0ZC"
                "bEprWDJPdHY3NWxZVThoOU1Ua293WVM4aFdvT2R1dTduOTNoVFVzdHl4WW85a1dTMU96a"
                "2p3eUNtZUV1VHR4dUI0ZU5iV1JhMmd4WTdZejN2Y2hBdFhCS3FqMXgzbzJOaEFtblhrdn"
                "pyaDU3RjRDVlBhbkx4R0RId2tEc1pmYTFWL1dMYXdSS0FXWk1ZM0NVUWdUdXgyVy84eEJ"
                "qVTRSNmZMSS94eWRib1Q5bXhUb3RGWm9rL2YwRW5MRXNHOUh6dzNIc2xLaHNsQnB3L1JP"
                "TnlaZGNlZ3g2d0VGSjQvN0h6VmhrdlpzWWw2aTJCWXRGZDlvMHFRS2dkV2VGd1pjNi9kT"
                "Xp0b2h2MDZLRU5tYk9PRUlxVFh4MDhNQTF4djBralpFWGVSQjgvcUw4SUdQZGZ0OE1Pbk"
                "F1WUhOTU5FUEUwaU1pWkNVRlVsRjFyMGhTbHBqWG5QMTVBK21lSitVSnJ3bzBUbXlwNTR"
                "EL3V5T0hWaUxMRHlhV2ZQalZWeFJzeUpzN0tzRzFaWk12eXdYR3doYlBJRmhXSXA4ZmJS"
                "NXBzVzNhdnZFU2xYQkR2a2gyNXYxUTRpNGVaZVRnRk0yM2pYeUdGSTFqaktmdDVvc3NQc"
                "2NFcWNtS3dYK2grN3RjZnl5MXdMYVJFWnZqZzhiT094Q3NMVFhCVTVqeTZ4cmJhU3NJTF"
                "ordkhRbEczUWdWMnpPbHJITjFtYjhZaTc4U2NzVFVTWTZncGFDRTdkWUsrUUkvNktOMjc"
                "0cFptMVlkRU9WTnBCUUF3NWNFclF4MXB3WTZDMytqUkNiK3VPK1l1eXpXY2VCS25nbVhZ"
                "d0tIQm9XeFd4V0x6T2YzQ1FDMHh2Z1ROVzRTMVJuRHVIVXdCcEJWS25oNXA1RENHZUhRS"
                "nNFTGV5TWdLNXpMcHJ3ZVQyOTZ2K1lOQnYwNnRGTlZJM1VXL3BNWlRRZW43dGV1VndHbX"
                "Yzems2RW50TnhBVnBHVnY1dDVvWnZSQWlucE80N1N4MHdmY3d5OW5SS3lMdll1dklLY1R"
                "0aHZHMXpJZ2ZBdzJTeUcrNmh3SG1VNWRQRXMycVBvZEFzMDNhdWszVm8yYjZRSTI1SENr"
                "YzllUUQwNXcvdTV2RjhObVRFak9CWG44T01vSnpIbmVaYVUwQkp5M3VKMHJ6aWl1MjVqW"
                "jEyRFExOVN5WjU3TThHR2ViTGZ1WkpTdnVjRjdKSy93c2F0M1MrendyQmh6NGJSMXkzQV"
                "pWN3VsSXB1b3NjdENaMWlHaFlYNGpISU1vY2JFTXJhc3hIemlyTnhVK1loZ0lyVDRxU2p"
                "oZk1JRFZxNlk1UFdvNXZaeEJ5VldIbGVZUEo2aXFsN1pGeE9yVWs5VGJXWkhZMml3QlFH"
                "VHBhRmpiek1yVk5POWdGUVlodkNQZVloeVZkNHRpSml3K1l4R3VReE5BY2Fab1AvdXVjS"
                "WxJT0pya1VIK042ZzVaeVFQS3hmcnBLVktXTjFuQ0JTem1RVml5R0szb3JCTzA0VDdtdn"
                "NNdDk2dFAyb2dUdHFKRUlRTGltRGJuUVVkTmxwMUIxUm1SZzVKb3l6N1FTY3ZSNDNxbUl"
                "6MkllbG9QSUhjbkM3dWR1aGdDRjE4cW0rM0tVZ0M2YTNQRnVmcm85WXJhblRwb3N4cC9l"
                "aVAzaDZkVnFvY0pQMG9MVDJWc1hpUnJYSm1HV0Z2NWtaUDRxVlBVd0RnZyswODl0QnpZU"
                "npvTkVIY3lsQkhzSzRVL0lCdmtnbjZQakxxallyWStQZitta2lPaDVJanYrZHZmaGtxd2"
                "1ZWUZ2K1RzK2trTkkvVmNZanhjblFxQ2xVY1RRazd2SnhZRWo3ZGE2OTJYVkJEcVFrWTh"
                "GQlYxVnJpSmR0a2N1dVk1cDB6cHl3bnlEakU0NG9Pd0tIbEZFdndCY3BLRXcrLzRyMHVH"
                "eVpTSWxRcWxWSlRVNG01cyszUXdiZWxtT3d5VVVDNEFWY0ZWU2x3RFVlV0tLZm9CK3FrO"
                "Vl3a244bzg2N3dXSW1MZW9NR2xiVUl0QnZybXdzYTlYUHQ4eE5GeEcvUlYrekY2a0g1V2"
                "l0dTVuYTlzTzdweHU2WUpPaE9LNHdyZ2FtVlVKSktkdU5ubnlDazRTeDNxcy9RdVFkQkd"
                "FSDErKzBML3BQOG9Oc0dSQitSMlczcm9WTXY4M3VVUUNFSlZZUXFSNXZndHovMVFVWnh6"
                "NVo4ek9PVFBUZFA1TStYbjBNeGRVY0Fxb2F3NEF4Z0l4aEwrU1J5UEdua0xlakFVZkNuQ"
                "zQ1emNNRzB3eTRyd3BmUUI5c3g1bTh4ZG9qUlZHa0VEclJpclNiUFB0YnVRaEFqeTlwNX"
                "BMK09uNktBTjgrcE93bExkZllPWlgzSHNBbnhIaWZtb0t3bmt4emtGS2o1djlxcHFQc0J"
                "YaFNtSWNyTWhKRjBNTnlYY0tCUXJnM0ZRNC9Fdk1lQTBDMGFQczRKZ2Q3bjZQUlo3MTVH"
                "bHdjNXZ3dDhDcnZlWjloVTFML04xakZGbXZLUEFTRTJjc2JhbG9XcXRSanFjb0NKYVBiW"
                "UV6MExrbzBzb0tYU09GT3VjU0ZwekhuYzJPc2hTSjRiWitWMmR5bnc3cWR5TmVtMDRLL1"
                "BieFBCNjFDdTBxaHdOZWszZ3Z0YWRXMDZhRnpzMHY2MjcrK050M2lVNU9XZkVrZE1NOW1"
                "xbzhjU3ZXZFdsU1p2TDlOZ0gxazAwcmdZT1Z0aVR6UUtVamlrZ3BoOEZqb0JUanV0djlx"
                "MlVKSFdVdnM0ZTRGYnd3ZzVvSFhWM0RRQWRKK0djN2UzZEVXcTlTWXUrZGQvWndGTTRUY"
                "nRJaUlkcjlIRlh5WklTVmozV0JnS2syemhhaHpoSHZqVDV2Vi9PSFdkVW9oOG1Na3dTSX"
                "Z1QXZOMXVBVTRRZS9FR0hJKzg4V1RWUGRSSE1BMloyRWhoc3BPbXd2TlNra3E2Mm0wYjV"
                "GZzhMdFhRWXl5ci9SZzBmUGdsSTB4bXM4eTM2VjlNZ29aZ2xQdVZMQ3NIek9lTWVjWFFv"
                "RmdyWG96enZ5VS96SnhyWUtNSlYyWHN4QzluYVVraHJZaTBvMmMvQk0vUVBxeE1kNHFjY"
                "nBxNlYvSEtFZ24ydHJzNThJd0NGNTZxaUNxSjM2RHRFclEwTm1jNUJWWS9sMWd1MXJ3OU"
                "ZYL0NoRXpzdDQ5dmtsYkoxQnRzMVE2WUVBcnpvVGxOaDYyN2pXS0U0cFBDUVZGQ0lHMkZ"
                "TZCttdmV2RE81NUtQMFB3WjBlR09sUU5NMU1hS2VQT1ozRFBDdXlOU1lFNHY4V29iNzE1"
                "L2IyeUJKTk5SVlM3bzNrcWFKOWpUUUNXaGZENUk2dWxJNDhvcTg1YXB2QUowcVBPTi9RV"
                "mxtUU03R0poMnJTd3VUMXFqMDhELytiaW9udnhqVHVXa010SU14aVFyRHpleGlqNVo2Sm"
                "pWd3Bab1B1bjlaNHNxMXF4NHRKODR2LzF1MDNtNENWcER4RE1zTHJ2MnZHTXhxTWkxZ1d"
                "Db0NRMGFlaFBPRXVjNlBzeGlEaVdORm1Zck5JanplUVA0K21RbVl3dlB1RTltQVBkVUZw"
                "RnRSNlduTVU3RjFMcmxQQU1XVUhuSUlPYnFoQTlrTVMrOUxRU3Y5dmt1RWFjVVVaY2gyR"
                "0dFNnVqOEMwKzE0SXpTU3BUUTIyWmxvelhydlFPc1dRWGJTalhmblVDL2xFcEgwbWx4N0"
                "5KRWNocllRVHVYa1NyYVB6a3RPSkI3a3BKeTVDOEZQTXpUdHEzZ0MzKzRHbE1JZ1NSKzJ"
                "XLzRmMGF5azQxN29oZnFkL0hhaU91V2kwdjRZeFQ2c09nUDlnbjh0TGxTQm5NRlQ2dytv"
                "VXBxMzBtcGo5SHdISjE4MURVa1ZPYjQycjllZm9PNWJhSVNUVmhSSmlvQUhRdWxJS25yS"
                "kpZVDhMZDBRMEViSHc0Sk9OS3lMcEoyKzluekExNkdWSU4rNnNyVSs0a204RGJJODlsdS"
                "8rUDRPbXRVbDgyaFR0eG40ZUdja1FlNzVuV3pXbWpMWFJYKzI4dTV2U2I0ZzQxY0RDTmZ"
                "pWmVucTYzVzRPeitEaGdiTjFwb2IzWjdnb1d6dnNUY0dTdzZUMW1DZzRhZ3A2dTQzZXJ5"
                "RVJNM1VsYUxqcEdqcXJyRDFRQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBT"
                "Ud5bzMifQ==",
            },
        .tokenManifest =
            "JAAAAAJxxV+"
            "s0wB9Q9UCEdBQUod0xXhhn4XaNKLRoGpwlCzdtEFPlsj6kCHnh5hR7i9QPpFcNb6+"
            "j9VmhCPzhtMXDyEaPHVk0g43AV25qOZ2bnPtsG7TrZrFPoRCn1MFPVlwth5Hd7f4rEorHP"
            "6G+Rcc/"
            "qxts+MNUdEYnspiqW2HjjkReaQGMvN6jBXZ+"
            "xB65OM4rkSWRbCFvk4S6WV1gZJnV0C5yk3cvYSUodajvDl0NMeiD1mGhAMIHApc+"
            "jUlmlZbX4DF+po+L4qohwtjkNn3QOHpIl7atbpOsx51fltew9VP4K1Q5Smn+"
            "jmBdlWtJNdyWLY4NUGHF74GjwD1hnxiffyYbHNssiuj85V0aRQroDrKKLSryEb88OkVBNq"
            "dBEhdfpMLuY/+2NfdOuBdOWHXJA77y7Lf7WcBHZje0WHZB4N/"
            "LMsKQwcWpzEVi2luJ9B5j47yyf7p6zQML/"
            "jTT4bgD3AOHkgMZMKh4fuBeNgx8YGhLUY73NuzjegzeWyeM2Qo55twNFOSFyDSPhnvao2+"
            "j40OI2kqN8piy60r1sJGz2YJbM1ra3zDjdMH8RDsuAv0ecrLt7YFniG8xPhuGY06e1P/"
            "98dVYcRsyHIuvWwR+uB0B9y9LQZLEILLm4rayVPGway/"
            "3kU877tyfbvtZqBlEKyL1M4EyluSpjBnKnFCmXXFlDF3UgeyC3ybeWp9uywNmcvWGkYcIo"
            "83hL8H5zsdzfkewr+DcIiN6iJoYIbTQEqc9CnhrYcFtkLW42is0lSirB7XjzPcSOIrcSr/"
            "B7Ijk/"
            "42f33exQz7y5LnzMp6KQltz4z2ThHs8qF6NxWsCTllhnyKtiirdFJI+"
            "3RH7nVgqpNspnV5OPEqTIWf+"
            "JGphEQlfIVr9j4aWzBjYK0zGPLyj4kn7L36I7w2EiCwQzEEJAS39H+"
            "p6Wk1QzGKiOYIX2kVDNDuh3ijVpco6s+"
            "2TFSulH6P3hlUtVQX1TuuW81LVNt5kvq1V6GtWU2U6GfynJRTE+J4QyTrGIAzwh+"
            "0mLRflv2FRUHijfABnFRY5aagJutBXOC0YcYcNLmftr4IwwrJVbFVE1xHlnizod1qJjwBf"
            "HApKRjjPUTYKfWSNf6ErHOinR5Y6P2ibUD7ckaU1VqtXX7NaVmPA+"
            "byjRDDeADQh2dJusaVYYmrPHEZOZvKQcOaVgPmQfpj3Ms8tpqhirGC7CEAF7+"
            "kDCawmm5cqH823i4xogtFnwtM/8y4foGLLNm5kBw73kfElr7saNvN3y7W1jnbqps/"
            "nrUx6qqD2B3gv14dOmoYA+W1hyqKlgZNO5okyl9T2ZDzlt1rpTNOOs79g4EBZOYY2YB+"
            "bTmYe9fTpLyvTZzm5hrJ0++"
            "eJiVIMR6CZ0EeWzH69JrqwM4liHhmv4esdXmxz8V8SmMdSbfHOx6GKNVy5sP79nW5VYlig"
            "JVH+"
            "sVBcO8S8XjCfhYLh6Xy5wmEotQtkbAlajht3Mfn1jvCxRbrQwqblJD7xoLN4bhF904+"
            "uShY1Jjxrjbyb/"
            "OuYn1ZAEEXryCZn+33muCFwK+jtcitonz5ZFV3SZYAI8cm+"
            "3IJaVt1YwAl6SFpwZlqrnNBfvpDwPQv5+hlNiAuKKvFWMpAq4+MZ/"
            "Xe4QJnZuPSPvuD7Mqitf1iu8uOZPIDk7/jWiJhoCHAb/"
            "Po6GOCgEeXMbF3mUt3XOdl4rj1xd32TmXGWkpfivGs+"
            "w7PA7fh4uTme3cG1YIDBE6PrFg86ayM/"
            "qGTrblXr92oQHq5SwkWeOONc8VfsR74OwsLqm7uDKUUmydJhC9nsM9RYUiUyZfz3bpRg0b"
            "q2ZkndPmp7sCbL0bja/JrnTEmMSVZZeEjhM0ZLLSNLIWTCOv7/"
            "Nb5gexxVO+MMis7E67lVLNnT/zKs3/UFZYt3UocxcqbGnyPheD4VFzjanTAMtG4kAx/"
            "CKWUx2iCrTSFgixYjsEal+"
            "SU6ACNZG8TI75l3fT7exH4QDvVyKYsZwrnhy6EhyW8TYmE13gtOvyNOsjQZ3DuobpNFKaV"
            "S0wjulNxgPe+"
            "63s5dMQ4T1KWVpgzDZLtapYMILfbgPkSl60UiNwsOTIMsG6tHHC29mLJYQFC+Luyv/"
            "7LTevAGL3cvk4zB0NMnV7uMLjn2zfvNKzgyPZ5oAqhct9CYihMvv+"
            "8IHyyprmRMgE9haTo/GKrh8m3d1lLRqlOseYxYwtbXkNeY3U3hcl62ehGjoVG6qf/"
            "JqTSEJ4oWrMRIuHLSkcT6YNJ7REc/"
            "iuLQ5RNGYD+xdQFMESIp2cRRipitJazDw1WrlqPUEUxfid+"
            "2xQB6Y7hZsblAh1jEwJxvDXPqEIW8ACoJH9FQnX5F7nxhbtEb0qF4RFw+"
            "KHYl6GpKPYIMvtIndsy2QQ5Bf1SvGH2rIaW4knFscSpOju276H1uNbngSoHyr1rp+"
            "IzWDtfl1AfnCHTU9iCuyKak49V1B5Ezx3D+Q/ACNrxpbHSLvfI0/"
            "5TrCkSx87Ays7HWi8EcTC/"
            "BQBumoj9gV7abPjz2uJSQh583WAYepHjqUZ0nRABWvyAwzlFMYSrhdm2q3Or3m9cFYmbHW"
            "8cgelo+"
            "EskFDhjaeoPSb9IiNWcaOEFMDA2h3zEwhndcqj8lgmbDEP7dtHe2ikNcAFD8Hxgkb2UZBj"
            "ptV+"
            "HRAegSYY3OM5q70XFCSJxOyeF2e0TG0dw9LVOYesT7Nb2l2lMzMXKl7FdqtgVZ5OHRTW2/"
            "7OdvVVUoOe+"
            "hboyZb8VUKVWA0ERqHlhoqe3ZrFfxfyRL4xJB4UjwYUoi1ZeAdOxKnOpzf8RgpYVp+"
            "ps0s3rnqFgqi00gIp792ueL8kjPikzN4FJHvlbifSgiRd0KMobrBs6MahceRwtlmQVkfug"
            "FTTf1H9AQrjVf077e2LWoeWVWPefA4ffeyBg97OmCNGqpvKugXCpqhmIE8AE0rvEHbQ9n6"
            "cJqOfcQEelxgrvx1S6G0nobHhc1jWl180fPBYs8tXNChAeXrV6xhT3/"
            "JCmR+xpf715q2Ed3g2uEvVJ/"
            "3x6sZHYHqYJpwBOVegZZ6GiDrjPasUtlqst8jP8gAamSS7iaqPH6ncQ4c0vl4Ne/"
            "mA5oUj+dGyVxLs8mxXV5lnfgKK/"
            "ndGJMx10Kqa5Dx+27MTxOq8E88Gz4imF2SRIXR8dAuCYhjk/"
            "+lsph9Op51Eu9Ec+Xg0u2+aFptEK5u+4mia+"
            "8olVhMoV1TKsfCUnJa9HRaUGWaG1F0MG3NvEWEqBugN+b/"
            "j4fdljEE7rFy+VHJinsdEF+"
            "G20m9Yn0FyWCnnCJDlwnctWc7CsMvtqA10IJALpzMND3Q09ZGDmHHVCrEL3SSNTGUflenE"
            "0hdrSIXUezsWo9fdee9OVcBuCnEno8Qh0c5MNat+My7q8i9xYaRgQO/"
            "4Km41p+D9g9rdSXfFoGN67vPJCF1gtGy5u3Vu6AdapuWtZB1mLnGhcsMJJIdZRLi5/"
            "hUCdFfsscFnQ4YuCqfD1ebo9MdKpEMYdldL2MsOVkKrnu8Pp61tyrzIqZoNIP5/"
            "cZc73ai9c8RaKm3bJs3IcKxx92jKc2v7j7w2/5J7EuY7YxWmBQEwyY8k9JhP1RWwl/"
            "060iQ0UgrDdkpZovgRtbA01W2seG/"
            "HF1lnDqY2C2BMOxC95mr9Go0RJCDJm1cqvGfq+f7ikJ3YicduNCO9wYM/1OAjAdxzhf/"
            "MW7znXwrqM9SC8/"
            "F5v+"
            "hVoMjxEgaTXxaoTWEMxyrpY0kFTaJ0BtKSNY3zLZfHMTZRg8crQqTUf9Zxr84xlw8byI1+"
            "WI3QuDbxU87abnqdSay50O6vE9L6tzymBTa3mRr9r7VGu9wavYbbqAe0N++"
            "3OBW8ZHPun1p4pyJMNzj7hjoCJfScUEtNllLh1rruMB31xcUIX1RNgcluQEQMR4xfZWiFt"
            "4Bj31cd7l2cieXdr4gULzguDNkljx7y+LOkJVrIMH3RSOuv6L+6AlcrmfSqy3X2bvOg+"
            "RJt9pYDXSwI0VXjPdzxLAkU/gfMh+rK1wKKfUxSDoJTmijewzFDumhCOo5yFuMC3jG+/"
            "aZnm5dS85dYTLF1hLqVudBQSRQr7iXftSL3ZHynIPDp59MDVuUUyB+wwTIS7PlrB/"
            "bonbLoyfuQ2ntrzZd25KUL49o34d+HRAe79CBsx6Yjo4Z0ALVTAB0Pgqg27vW/"
            "6SD3YvHOwRu0iZG9ik431T5g/"
            "Hz5XXvQ7eG6PhffzVzl9nOpqateMVHEasEIkibqFg4Y8AAEWGqmTriKM/"
            "gI7EoJZq9XWTRqmpMMbXLzNI+1l29Hp/"
            "lkDflAa7VeyCJH2vrTKoSel5LT8P9zMnjxivuH6Q1cxUO0VsP+"
            "BxWEXqzf9PjJtdBn59Li0UIiG3p2e1OWjpJ4IEl9naQvbhi8sUZJ9hzJudk79UhzzDofEZ"
            "5C6AmZFRO3ZOjOPRWHzOpRXS1ODIdXxkCqT4Aodaw4x7QeKT90yw+"
            "Exbx4HxTZ45Ql5R3I4u5+"
            "MDfdR2yYyv3Ncnl52livE1ytcP7qhlkHJErgwRA12uJKocPBtRowJMNWXjIijuPJPtDl4A"
            "3FvECL61UMEotIOC6aglXXksTLSM0+L0hs8OKKmQrhGCtcnLXtE+"
            "2wV6Z0oAcF3xcgZz8zTCzDveIj9fjnu0w3vkaOOCoOTzZRRtcbSkkDlAaB8QlbbNdCbRP4"
            "xGXCm8KhTFLYif/xYFfuV+NJeg4REbl5dgtRdV9x/Y9Pj06eDy1cvKAdaf90oEXShFh9/"
            "7LzyJq/"
            "HxJA81Am5WBaeoITxgk9B+"
            "h6OtcyVqF4UbEAWLRgmOnyprWmldgyzBhW7ikqeQNZ89tIfc23aoeAGvy9phZQ/"
            "8Vgxn8EmS7woLMj1lvs5YCN8EKfRcyl7zqaEl5XCjvTzHcLzztLeEOZQsMABjFQ5uKhNo5"
            "pA/hMW059qZgSall/BDmQTi7TyG1dsH6/"
            "+wzvQkWhOWG6YV8u6xmpBpvS3jE4zbFMT5zFIIeweGFX+"
            "epFEi5qTiUvC6OUdpbhBB0vTymYkwecAmh8gfSj2IaU9uC+"
            "Ec8lqv6TmgiuH3qei2pABsO9CjVRgRMnJEXEL2i3YISmcroCNs2dOHY8WHqPumcTVuXOD4"
            "nDmJ/B9y5u91rmoxzpUQxbnwH4B5kXS6OcfjxkWdQxrfUwXxbxGODYSZ/"
            "V16+P4G4I+WcPuKrAcFv77/cb1InUj/PmgGq2Fa84uZVj2+FDouIs/"
            "0khqDqvAGysd5NlwiK3VoCPoPzYnlk0e+SdZHNF6h/"
            "H0pcMxQ97jdmepl8Z35dsN6q6UxvN9ra3iyqxIfIZkzpTun5LektluWEYtiQ8k+"
            "AEGLoo3zii/TF1o7HXHCMfpO/"
            "8I0T0ktaz71kDqNYe47V3LkXCYhP0nLIRYWQjCaI34xHb8r/"
            "L5Y+xtt7lHxwC3Kz5v7nWogbEWty1uMmSJhNt8rExd6l3mT0+VnZeINrigXzt9os/tC4/"
            "ydVDehgfg93bLl1XQSLcqFIwy56SLvB8tEhVgmFZKZf17L7LlbL/"
            "scPPj+nZAwhajYLb2BpqHwSX6QiO2pFZ/Jp42I5IW5nyQsCxt8F/"
            "lVTS218qoWxIafS5+qWROWHPhyLZQu0y/ob3JFMGkoJAPgsgmbNoOKLwmorX4CxhHskI/"
            "jd5pvWeAixp4Tjal2zahixlbeTrNWEizzPLpMx01Yn8UQkOWI5eW5FOFj5pSwGofJ5BG74"
            "3fyz42VvzbgIiuu7nurE277oi4y5ZJhyinh6b4FgCJoYDYTCX3/"
            "Tgimj6KKLVmOykBPgll4PRkMwxBf3xQxFSyaNyeUaT+"
            "mwCfZRsR5oBRof2D8fSb929UW77MBmTPQyaG4FC0R9tGnIlEKn1aa5qBq0c0jIKbxbpwup"
            "roaOOGj7+0Lqw0c3GNOPH9dpeHx6v3mOa4D/"
            "pwMQiaA+Ix8zPRSCxHStZzWk++A9IuWzcdc5ukNlt0xa7VmL3frMNpG+"
            "2N8H3cvNTxLm6j503GmzuusM2HGlgVaubKWjqquoLeMVBtkr7yrPY21ZLrgnjpAE4Jef/"
            "91926YPRmldNVWVIND352+"
            "bCjVLtMl7pDeLFA8FMTSzxhEjl3MDTXHhkLWJqUuMeZxkw9VQUUlmWW/"
            "uu9LyWnrildPNSPOmbPabZG4vRQW6iuKtJexekolwntlojXPaNSA4Pegl/"
            "JXtZ5M8wbnsaCLSYYA2iQMae8wDsIeB1Y6oV0cefEHL3Rch7f6uVa/"
            "bdv8x7HrXPn0TJbjFbFa45NAKk0dY5KFhgMCIN/regQZI7oP/"
            "WL4wpd+qTvqistJ9wR1WmMyjPMbs0sd/tkkah0/"
            "aCPwYPxEYjQckafiqDwaIGid25YnyA+tOQxUA/"
            "6zC3tUMXDxaIiro6CjEgrGnqQrDI3v+YnH8I9excBZCF9X1vINPhk9eRV1SlrfSBHhXw/"
            "wMEYx5pN0xVkJh7XMAmhycw/txlmj/"
            "oHpsEAcX+"
            "QSIiMIXGbSoI4KMkWmYc5HvrCJaGAHRAqwpKMSgJLpQlWfQZNP5jJSY70bmn1FbqPAPqyv"
            "GXzbQC7ht299P5c5HxdjQdh6fx7SKysXwYwicVJWLO22RiwYxrAfOf/"
            "yEzq3cbgAhs3vBkHqjt67QZUjod06A2NrAVhnStkzU1tnUEsXdfgEOx7UGJpBdV+"
            "wXECNCkVwof1jZHgrwYU98QaAAQaQmJ2eX6Cm63w9wwRFh4oLT9DW3emweHt+"
            "RMbHCMpKzNAZXilp6y8wM3k5vAAO0xbZXl+nqK8zNDk9fb+"
            "AAAAAAAAAAAAAAAAAAAAAAANHC8/dxN2YWxpZGF0b3IxLnhycGwub3JncBLJs/"
            "hYoGia3Qk7beb5Wd4WBLOlky1OXNxJc5Qof/"
            "84K9zeM8PLQdoqfGzaZZVJiL1FcFBlJkX2Otv75lYU8h9MTkowYS8hWoOduu7n93hTUsty"
            "xYo9kWS1OzkjwyCmeEuTtxuB4eNbWRa2gxY7Yz3vchAtXBKqj1x3o2NhAmnXkvzrh57F4C"
            "VPanLxGDHwkDsZfa1V/WLawRKAWZMY3CUQgTux2W/8xBjU4R6fLI/xydboT9mxTotFZok/"
            "f0EnLEsG9Hzw3HslKhslBpw/RONyZdcegx6wEFJ4/"
            "7HzVhkvZsYl6i2BYtFd9o0qQKgdWeFwZc6/"
            "dMztohv06KENmbOOEIqTXx08MA1xv0kjZEXeRB8/"
            "qL8IGPdft8MOnAuYHNMNEPE0iMiZCUFUlF1r0hSlpjXnP15A+meJ+UJrwo0Tmyp54D/"
            "uyOHViLLDyaWfPjVVxRsyJs7KsG1ZZMvywXGwhbPIFhWIp8fbR5psW3avvESlXBDvkh25v"
            "1Q4i4eZeTgFM23jXyGFI1jjKft5ossPscEqcmKwX+h+"
            "7tcfyy1wLaREZvjg8bOOxCsLTXBU5jy6xrbaSsILZ+"
            "vHQlG3QgV2zOlrHN1mb8Yi78ScsTUSY6gpaCE7dYK+QI/"
            "6KN274pZm1YdEOVNpBQAw5cErQx1pwY6C3+jRCb+uO+"
            "YuyzWceBKngmXYwKHBoWxWxWLzOf3CQC0xvgTNW4S1RnDuHUwBpBVKnh5p5DCGeHQJsELe"
            "yMgK5zLprweT296v+YNBv06tFNVI3UW/"
            "pMZTQen7teuVwGmv3zk6EntNxAVpGVv5t5oZvRAinpO47Sx0wfcwy9nRKyLvYuvIKcTthv"
            "G1zIgfAw2SyG+6hwHmU5dPEs2qPodAs03auk3Vo2b6QI25HCkc9eQD05w/"
            "u5vF8NmTEjOBXn8OMoJzHneZaU0BJy3uJ0rziiu25jZ12DQ19SyZ57M8GGebLfuZJSvucF"
            "7JK/"
            "wsat3S+zwrBhz4bR1y3AZV7ulIpuosctCZ1iGhYX4jHIMocbEMrasxHzirNxU+"
            "YhgIrT4qSjhfMIDVq6Y5PWo5vZxByVWHleYPJ6iql7ZFxOrUk9TbWZHY2iwBQGTpaFjbzM"
            "rVNO9gFQYhvCPeYhyVd4tiJiw+YxGuQxNAcaZoP/"
            "uucIlIOJrkUH+"
            "N6g5ZyQPKxfrpKVKWN1nCBSzmQViyGK3orBO04T7mvsMt96tP2ogTtqJEIQLimDbnQUdNl"
            "p1B1RmRg5Joyz7QScvR43qmIz2IeloPIHcnC7uduhgCF18qm+"
            "3KUgC6a3PFufro9YranTposxp/"
            "eiP3h6dVqocJP0oLT2VsXiRrXJmGWFv5kZP4qVPUwDgg+089tBzYRzoNEHcylBHsK4U/"
            "IBvkgn6PjLqjYrY+Pf+mkiOh5Ijv+dvfhkqwmYYFv+Ts+kkNI/"
            "VcYjxcnQqClUcTQk7vJxYEj7da692XVBDqQkY8FBV1VriJdtkcuuY5p0zpywnyDjE44oOw"
            "KHlFEvwBcpKEw+/"
            "4r0uGyZSIlQqlVJTU4m5s+3QwbelmOwyUUC4AVcFVSlwDUeWKKfoB+"
            "qk9Ywkn8o867wWImLeoMGlbUItBvrmwsa9XPt8xNFxG/"
            "RV+zF6kH5Witu5na9sO7pxu6YJOhOK4wrgamVUJJKduNnnyCk4Sx3qs/QuQdBGEH1++0L/"
            "pP8oNsGRB+R2W3roVMv83uUQCEJVYQqR5vgtz/"
            "1QUZxz5Z8zOOTPTdP5M+Xn0MxdUcAqoaw4AxgIxhL+"
            "SRyPGnkLejAUfCnC45zcMG0wy4rwpfQB9sx5m8xdojRVGkEDrRirSbPPtbuQhAjy9p5pL+"
            "On6KAN8+"
            "pOwlLdfYOZX3HsAnxHifmoKwnkxzkFKj5v9qpqPsBXhSmIcrMhJF0MNyXcKBQrg3FQ4/"
            "EvMeA0C0aPs4Jgd7n6PRZ715Glwc5vwt8CrveZ9hU1L/"
            "N1jFFmvKPASE2csbaloWqtRjqcoCJaPbYEz0Lko0soKXSOFOucSFpzHnc2OshSJ4bZ+"
            "V2dynw7qdyNem04K/"
            "PbxPB61Cu0qhwNek3gvtadW06aFzs0v627++"
            "Nt3iU5OWfEkdMM9mqo8cSvWdWlSZvL9NgH1k00rgYOVtiTzQKUjikgph8FjoBTjutv9q2U"
            "JHWUvs4e4Fbwwg5oHXV3DQAdJ+Gc7e3dEWq9SYu+dd/"
            "ZwFM4TbtIiIdr9HFXyZISVj3WBgKk2zhahzhHvjT5vV/"
            "OHWdUoh8mMkwSIvuAvN1uAU4Qe/"
            "EGHI+88WTVPdRHMA2Z2EhhspOmwvNSkkq62m0b5Fg8LtXQYyyr/"
            "Rg0fPglI0xms8y36V9MgoZglPuVLCsHzOeMecXQoFgrXozzvyU/"
            "zJxrYKMJV2XsxC9naUkhrYi0o2c/BM/QPqxMd4qcbpq6V/"
            "HKEgn2trs58IwCF56qiCqJ36DtErQ0Nmc5BVY/l1gu1rw9FX/"
            "ChEzst49vklbJ1Bts1Q6YEArzoTlNh627jWKE4pPCQVFCIG2FSd+"
            "mvevDO55KP0PwZ0eGOlQNM1MaKePOZ3DPCuyNSYE4v8Wob715/"
            "b2yBJNNRVS7o3kqaJ9jTQCWhfD5I6ulI48oq85apvAJ0qPON/"
            "QVlmQM7GJh2rSwuT1qj08D/"
            "+bionvxjTuWkMtIMxiQrDzexij5Z6JjVwpZoPun9Z4sq1qx4tJ84v/"
            "1u03m4CVpDxDMsLrv2vGMxqMi1gWCoCQ0aehPOEuc6PsxiDiWNFmYrNIjzeQP4+"
            "mQmYwvPuE9mAPdUFpFtR6WnMU7F1LrlPAMWUHnIIObqhA9kMS+"
            "9LQSv9vkuEacUUZch2GGE6uj8C0+14IzSSpTQ22ZlozXrvQOsWQXbSjXfnUC/"
            "lEpH0mlx7NJEchrYQTuXkSraPzktOJB7kpJy5C8FPMzTtq3gC3+4GlMIgSR+2W/"
            "4f0ayk417ohfqd/"
            "HaiOuWi0v4YxT6sOgP9gn8tLlSBnMFT6w+"
            "oUpq30mpj9HwHJ181DUkVOb42r9efoO5baISTVhRJioAHQulIKnrJJYT8Ld0Q0EbHw4JON"
            "KyLpJ2+9nzA16GVIN+6srU+4km8DbI89lu/"
            "+P4OmtUl82hTtxn4eGckQe75nWzWmjLXRX+28u5vSb4g41cDCNfiZenq63W4Oz+"
            "DhgbN1pob3Z7goWzvsTcGSw6T1mCg4agp6u43eryERM3UlaLjpGjqrrD1QAAAAAAAAAAAA"
            "AAAAAAAAAAAAAAAAAAAAAMGyo3",
        .invalidTokenBlob = {"INVALID_TOKEN_BLOB"},
    };

    void
    testKeyType(KeyTypeTestData const& testData, beast::Journal const& journal)
    {
        testcase(testData.name);

        auto const seed = parseBase58<Seed>(testData.seed);
        auto const tokenSecret =
            parseBase58<SecretKey>(TokenType::NodePrivate, testData.tokenSecretStr);
        auto const m = deserializeManifest(
            base64Decode(testData.tokenManifest), EnabledAlgorithms::compiled());
        BEAST_EXPECT(seed && tokenSecret && m);
        if (!seed || !tokenSecret || !m)
            return;

        // Keys/ID when using [validation_seed]
        SecretKey const seedSecretKey = generateSecretKey(testData.keyType, *seed);
        PublicKey const seedPublicKey = derivePublicKey(testData.keyType, seedSecretKey);
        NodeID const seedNodeID = calcNodeID(seedPublicKey);

        // Keys when using [validation_token]
        auto const& tokenSecretKey = *tokenSecret;
        auto const tokenPublicKey = derivePublicKey(testData.keyType, tokenSecretKey);
        NodeID const tokenNodeID = calcNodeID(m->masterKey);

        {
            // No config -> no key but valid
            Config const c;
            ValidatorKeys const k{c, journal};
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
            BEAST_EXPECT(!k.configInvalid());
        }
        {
            // validation seed section -> empty manifest and valid seeds
            Config c;
            c.section(Sections::kValidationSeed).append(testData.seed);
            c.section(Sections::kValidatorKeyType).append(testData.name);

            ValidatorKeys k{c, journal};
            BEAST_EXPECT(k.keys);
            if (k.keys)
            {
                BEAST_EXPECT(k.keys->publicKey == seedPublicKey);
                BEAST_EXPECT(
                    Slice(k.keys->secretKey.data(), k.keys->secretKey.size()) ==
                    Slice(seedSecretKey.data(), seedSecretKey.size()));
            }
            BEAST_EXPECT(k.nodeID == seedNodeID);
            BEAST_EXPECT(k.manifest.empty());
            BEAST_EXPECT(!k.configInvalid());
        }

        {
            // validation seed bad seed -> invalid
            Config c;
            c.section(Sections::kValidationSeed).append("badseed");

            ValidatorKeys const k{c, journal};
            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        {
            // validator token
            Config c;
            c.section(Sections::kValidatorToken).append(testData.tokenBlob);
            c.section(Sections::kValidatorKeyType).append(testData.name);
            ValidatorKeys k{c, journal};

            BEAST_EXPECT(k.keys);
            if (k.keys)
            {
                BEAST_EXPECT(k.keys->publicKey == tokenPublicKey);
                BEAST_EXPECT(
                    Slice(k.keys->secretKey.data(), k.keys->secretKey.size()) ==
                    Slice(tokenSecretKey.data(), tokenSecretKey.size()));
            }
            BEAST_EXPECT(k.nodeID == tokenNodeID);
            BEAST_EXPECT(k.manifest == testData.tokenManifest);
            BEAST_EXPECT(!k.configInvalid());
        }
        {
            // invalid validator token
            Config c;
            c.section(Sections::kValidatorToken).append("badtoken");
            c.section(Sections::kValidatorKeyType).append(testData.name);
            ValidatorKeys const k{c, journal};
            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        {
            // Cannot specify both
            Config c;
            c.section(Sections::kValidationSeed).append(testData.seed);
            c.section(Sections::kValidatorToken).append(testData.tokenBlob);
            ValidatorKeys const k{c, journal};

            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        {
            // Token manifest and private key must match
            Config c;
            c.section(Sections::kValidatorToken).append(testData.invalidTokenBlob);
            c.section(Sections::kValidatorKeyType).append(testData.name);
            ValidatorKeys const k{c, journal};

            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }
    }

    // A token whose Dilithium secret has a tr that does not match the manifest's signing key makes
    // the configuration invalid.
    void
    testDilithiumTokenTrMismatch(beast::Journal const& journal)
    {
        testcase("dilithium token secret with a mismatched tr");

        auto const secret =
            parseBase58<SecretKey>(TokenType::NodePrivate, dilithiumData_.tokenSecretStr);
        if (!BEAST_EXPECT(secret && secret->size() == SecretKey::kDilithiumSize))
            return;

        // clang-tidy does not see that BEAST_EXPECT checks `secret`
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        auto const changed = jtx::withChangedTr(*secret);

        json::Value token;
        token["manifest"] = dilithiumData_.tokenManifest;
        token["validation_secret_key"] = strHex(Slice{changed.data(), changed.size()});
        Config c;
        c.section(Sections::kValidatorToken).append(base64Encode(to_string(token)));
        c.section(Sections::kValidatorKeyType).append(dilithiumData_.name);
        ValidatorKeys const k{c, journal};
        BEAST_EXPECT(k.configInvalid());
        BEAST_EXPECT(!k.keys);
    }

    // [validator_key_type] in the main file and in the validators file must name the same type.
    void
    testDifferingKeyTypes(beast::Journal const& journal)
    {
        testcase("validator_key_type values that differ");

        xrpl::detail::FileDirGuard const validators(
            *this,
            "test_cfg",
            "validators_differing_key_type.txt",
            "[validators]\nn949f75evCHwgyP4fPVgaHqNHxUVN15PsJEZ3B3HnXPcPjcZAoy7\n\n"
            "[validator_key_type]\ndilithium\n");
        Config c;
        c.loadFromString(
            std::format(
                "[validation_seed]\n{}\n\n[validator_key_type]\nsecp256k1\n\n[validators_file]\n{}"
                "\n",
                secpData_.seed,
                absolute(validators.file()).string()));
        BEAST_EXPECT(!configuredValidatorKeyType(c));
        ValidatorKeys const k{c, journal};
        BEAST_EXPECT(k.configInvalid());
        BEAST_EXPECT(!k.keys);
    }

public:
    void
    run() override
    {
        // We're only using Env for its Journal.  That Journal gives better
        // coverage in unit tests.
        test::jtx::Env env{*this, test::jtx::envconfig(), nullptr, beast::Severity::Disabled};
        beast::Journal const journal{env.app().getJournal("ValidatorKeys_test")};

        testKeyType(secpData_, journal);
        testKeyType(dilithiumData_, journal);
        testDilithiumTokenTrMismatch(journal);
        testDifferingKeyTypes(journal);
    }
};

BEAST_DEFINE_TESTSUITE(ValidatorKeysV2, app, xrpl);

}  // namespace xrpl::test
