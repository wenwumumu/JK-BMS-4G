function local taskname="M100P"
    log.info(taskname,"start")
    local nid = 1
    local uid = 1
    local lastSendTime = os.time() - 10
    local gpsInterval = 10
    local lastLbsTime = os.time() - 151
    local lbsInterval = 151

    PronetStopProRecCh(nid)
    PerSetDo(1,1)

    while true do
        local currentTime = os.time()

        -- ========== 网络下行 ==========
        local netr = PronetGetRecChAndDel(nid)
        if netr then
            log.info(taskname,"netr",netr)
            local j = json.decode(netr)
            if j and type(j)=="table" and j.cmd then
                if j.cmd == "on1" then
                    PerSetDo(1,1)
                elseif j.cmd == "off1" then
                    PerSetDo(1,0)
                elseif j.cmd == "reboot" then
                    sys.reboot()
                elseif j.cmd == "setgps" then
                    if type(j.interval)=="number" and j.interval>=1 then
                        gpsInterval = j.interval
                    end
                else
                    -- 未知cmd，原文透传串口
                    UartSetSendCh(uid, netr)
                end
            else
                -- 非JSON或无cmd字段，原文透传串口
                UartSetSendCh(uid, netr)
            end
        end

        -- ========== GPS定时上报 ==========
        if currentTime - lastSendTime >= gpsInterval then
            lastSendTime = currentTime
            if libgnss.isFix() then
                local rmc = libgnss.getRmc(2)
                if rmc and rmc.lng ~= 0 and rmc.lat ~= 0 then
                    local updata = string.format("gps:%.6f,%.6f,%.2f", rmc.lng, rmc.lat, rmc.speed or 0)
                    if 1 == PronetGetNetSta(nid) then
                        PronetSetSendCh(nid, updata)
                    end
                end
            end
        end

        -- ========== LBS定时上报 ==========
        if currentTime - lastLbsTime >= lbsInterval then
            lastLbsTime = currentTime
            local lbsLng, lbsLat = GetLbs()
            lbsLng = lbsLng or 0
            lbsLat = lbsLat or 0
            local csq = mobile.csq() or 0
            if lbsLng ~= 0 and lbsLat ~= 0 then
                local lbsData = string.format("lbs:%.6f,%.6f,%d", lbsLng, lbsLat, csq)
                if 1 == PronetGetNetSta(nid) then
                    PronetSetSendCh(nid, lbsData)
                end
            end
        end

        -- ========== 串口→云上行 ==========
        local uartr = UartGetRecChAndDel(uid)
        if uartr and #uartr > 0 then
            if 1 == PronetGetNetSta(nid) and #uartr <= 1024 then
                PronetSetSendCh(nid, uartr)
            end
        end

        sys.wait(100)
    end
end
