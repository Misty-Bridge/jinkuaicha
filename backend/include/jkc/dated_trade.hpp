#pragma once

#include <string>

namespace jkc::trade {
// Fixed SQL for the fund_daily alias d. Null volume can be historical;
// a close sourced from a quote always needs a positive lot count.
// The standalone board.sql carries the same expression (checked by CMake).
inline const std::string dated_trade_sql=R"JKCGUARD(COALESCE(
            d.close>0 AND d.close<'Infinity'::numeric
            AND d.suspension_status IS DISTINCT FROM 'suspended'
            AND (d.open IS NULL OR (d.open>0 AND d.open<'Infinity'::numeric))
            AND (d.high IS NULL OR (d.high<'Infinity'::numeric AND d.high>=greatest(d.open,d.close)))
            AND (d.low IS NULL OR (d.low>0 AND d.low<=least(d.open,d.close)))
            AND (d.volume>0 OR (d.volume IS NULL AND
                 lower(btrim(coalesce(d.data_source,''),E' \t\r\n'))<>'qt_close'))
            AND (d.amount IS NULL OR (d.amount>0 AND d.amount<'Infinity'::numeric) OR
                 (d.amount=0 AND d.volume>0
                  AND lower(btrim(d.data_source,E' \t\r\n')) IN ('tencent_kline','qt_close')
                  AND greatest(d.close,d.open,d.high)*(d.volume::numeric+1)<100))
            AND (CASE WHEN d.data_source IN ('tencent_kline','qt_close','eastmoney_kline') THEN true
                      ELSE lower(btrim(coalesce(d.data_source,''),E' \t\r\n')) !~
                          '(^fallback$|^verified_zero$|qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))' END)
        ,false))JKCGUARD";
} // namespace jkc::trade
