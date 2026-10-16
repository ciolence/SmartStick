package com.smartstick.companion.link

/**
 * 手杖链路协议解析（WORKFLOW_V2 §7，v1.0 冻结）
 *
 * 手杖 → 手机（ASCII 行，\r\n 结尾，≤64B）:
 *   P,<ms>,<usl>,<usr>,<lvl>,<st>,<mv>,<ev>,<errc>   1Hz 遥测
 *   E,<NAME>                                          事件边沿（FALL/OBS_STOP/DEGRADED/BAT_LOW/BAT_CRIT/US1_FAIL/US2_FAIL）
 *   A,<CMD>,OK | A,<CMD>,ERR,<code>                   命令应答（code 1=门控 2=状态 3=越界）
 *
 * 手机 → 手杖:
 *   C,HB（3s 心跳，不应答） / C,STOP / C,CLEAR / C,MUTE,0|1 / C,FALL / C,TURN,L|R,ms,duty
 */
object Protocol {

    const val INVALID_US = 65535

    val STATE_NAMES = listOf("BOOT", "SELFTEST", "IDLE", "GUIDE", "SOS", "DEGRADED", "FAULT")

    data class Telemetry(
        val ms: Long,
        val usl: Int,
        val usr: Int,
        val lvl: Int,
        val st: Int,
        val mv: Int,
        val ev: Int,
        val errc: Int
    ) {
        val stateName: String
            get() = STATE_NAMES.getOrElse(st) { "ST$st" }

        val uslText: String
            get() = if (usl == INVALID_US) "--" else "$usl"

        val usrText: String
            get() = if (usr == INVALID_US) "--" else "$usr"
    }

    data class Ack(val cmd: String, val ok: Boolean, val code: Int)

    data class StickEvent(val name: String)

    fun parse(line: String): Any? {
        val s = line.trim()
        if (s.isEmpty()) return null
        val f = s.split(',')
        return when (f[0]) {
            "P" -> parseTelemetry(f)
            "E" -> if (f.size >= 2) StickEvent(f[1]) else null
            "A" -> if (f.size >= 3) {
                Ack(f[1], f[2] == "OK", f.getOrNull(3)?.toIntOrNull() ?: 0)
            } else null
            else -> null
        }
    }

    private fun parseTelemetry(f: List<String>): Telemetry? {
        if (f.size < 9) return null
        return try {
            Telemetry(
                ms = f[1].toLong(),
                usl = f[2].toInt(),
                usr = f[3].toInt(),
                lvl = f[4].toInt(),
                st = f[5].toInt(),
                mv = f[6].toInt(),
                ev = f[7].toInt(),
                errc = f[8].toInt()
            )
        } catch (e: NumberFormatException) {
            null
        }
    }
}
