|| coalesce((SELECT jsonb_build_object('purchase_fee_rate',purchase_fee_rate,
 'redemption_fee_rate',redemption_fee_rate,'purchase_limit',purchase_limit,
 'purchase_status',purchase_status,'redeem_status',redeem_status)
 FROM fund_fee WHERE code=p.code),'{}'::jsonb)
|| coalesce((SELECT jsonb_build_object('holdings',holdings,'holding_quarter',quarter)
 FROM fund_holdings WHERE code=p.code),'{"holdings":[],"holding_quarter":null}'::jsonb)
